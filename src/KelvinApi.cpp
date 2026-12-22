#include "MfrPolicy.hpp"
#include "KelvinApi.hpp"

#include <set>

#include <sys/stat.h>
#include <chrono>
#include <filesystem>
#include <system_error>

#include <cstdio>
#include <optional>
#include <sstream>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iostream>

#include "Browse.hpp"
#include "Constraints.hpp"
#include "Requirements.hpp"
#include "Select.hpp"
#include "Views.hpp"

namespace kelvin {
namespace api {
namespace {

bool file_exists(const std::string& p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && (st.st_mode & S_IFREG);
}

std::optional<double> opt_num(const json& o, const char* key) {
    if (o.is_object() && o.contains(key) && o.at(key).is_number()) return o.at(key).get<double>();
    return std::nullopt;
}
bool opt_bool(const json& o, const char* key, bool dflt) {
    if (o.is_object() && o.contains(key) && o.at(key).is_boolean()) return o.at(key).get<bool>();
    return dflt;
}
std::optional<std::string> opt_str(const json& o, const char* key) {
    if (o.is_object() && o.contains(key) && o.at(key).is_string())
        return o.at(key).get<std::string>();
    return std::nullopt;
}
size_t opt_size(const json& o, const char* key, size_t dflt) {
    if (o.is_object() && o.contains(key) && o.at(key).is_number_unsigned())
        return o.at(key).get<size_t>();
    if (o.is_object() && o.contains(key) && o.at(key).is_number_integer()) {
        auto v = o.at(key).get<long long>();
        if (v > 0) return static_cast<size_t>(v);
    }
    return dflt;
}

// switching frequency (Hz) from options: opFsw | switchingFrequency | operatingPoint.fsw
std::optional<double> op_fsw_of(const json& options) {
    if (auto v = opt_num(options, "opFsw")) return v;
    if (auto v = opt_num(options, "switchingFrequency")) return v;
    if (options.is_object() && options.contains("operatingPoint"))
        if (auto v = opt_num(options.at("operatingPoint"), "fsw")) return v;
    return std::nullopt;
}

}  // namespace

Family family_from_string(const std::string& s) {
    if (s == "mosfet" || s == "mosfets") return Family::Mosfet;
    if (s == "diode" || s == "diodes") return Family::Diode;
    if (s == "capacitor" || s == "capacitors") return Family::Capacitor;
    if (s == "resistor" || s == "resistors") return Family::Resistor;
    if (s == "controller" || s == "controllers") return Family::Controller;
    if (s == "igbt" || s == "igbts") return Family::Igbt;
    if (s == "bjt" || s == "bjts") return Family::Bjt;
    if (s == "varistor" || s == "varistors") return Family::Varistor;
    if (s == "magnetic" || s == "magnetics") return Family::Magnetic;
    if (s == "analog" || s == "analog_ics" || s == "analog_ic") return Family::Analog;
    if (s == "timing" || s == "timing_devices" || s == "timing_device" || s == "timebase")
        return Family::Timing;
    if (s == "connector" || s == "connectors") return Family::Connector;
    throw InvalidOptions("unknown category: " + s);
}

Engine::Engine(std::string data_dir, std::string cache_dir, bool quiet)
    : data_dir_(std::move(data_dir)), cache_dir_(std::move(cache_dir)), quiet_(quiet) {}

std::string Engine::ndjson_path(Family f) const {
    return data_dir_ + "/" + family_file(f);
}
// The DEPLOY artifact's name, which is fixed: the manifest names <family>.kidx
// and the SPA fetches exactly that. Distinct from the cache path below, and the
// distinction is the whole point — an Engine's cache may be shared between
// catalogues and must be keyed to tell them apart, while a built index is one
// catalogue's published file and must be named what its manifest says.
//
// These were the same function until v12, and the cache fix silently renamed
// every deployed shard to <family>-<hash>.kidx while the manifest went on
// saying <family>.kidx. Nothing failed at build time; the SPA would simply have
// 404'd on every shard.
std::string Engine::published_shard_path(Family f) const {
    return cache_dir_ + "/" + std::string(family_name(f)) + ".kidx";
}

std::string Engine::shard_path(Family f) const {
    // The DATA DIR is part of the cache key, not just the family. Without it two
    // Engines over different catalogues share one cache file: whichever ran last
    // overwrote <family>.kidx, and the other then loaded a shard whose byte offsets
    // address a DIFFERENT file. That surfaced as a JSON parse error from the middle
    // of a record ("last read: 'c'"), naming neither file nor offset, in whichever
    // test happened to run second — a genuinely order-dependent corruption of the
    // record fetch. The staleness check cannot save this: it rebuilds for the caller
    // that notices, and the rebuild is what invalidates the other one's shard.
    //
    // Deployed shards are NOT affected: tools/kelvin_index_main.cpp writes those, and
    // still writes <family>.kidx, which is what the manifest and the SPA fetch.
    uint64_t h = 1469598103934665603ULL;                       // FNV-1a 64
    for (unsigned char c : data_dir_) { h ^= c; h *= 1099511628211ULL; }
    char tag[17];
    std::snprintf(tag, sizeof tag, "%016llx", static_cast<unsigned long long>(h));
    return cache_dir_ + "/" + std::string(family_name(f)) + "-" + tag + ".kidx";
}

// Generic load-or-build for one family. Persists to cache_dir_ when set; rebuilds (incremental
// when the file is an append-only extension) when the shard is stale.
namespace {

// ---- verification receipt ---------------------------------------------------------------------
// shard_stale_reason() streams the WHOLE source NDJSON through a hash on every cold load. On the
// public server (8 GB host, spinning disk, 40 MB/s read cap) that was 3.6 GB for capacitors and
// 4.2 GB for resistors each time an engine opened the family: searches timed out at 120 s and the
// disk the box shares stalled for minutes (2026-12-18). So once a shard passes the full check,
// <shard>.verified records the exact files it was checked against: the source's device, inode,
// size and modification time (ns), the shard file's inode, size and modification time, and the
// hashes. A later load skips the full re-read ONLY while every one of those still matches; the
// cheap checks (extractor code, source size) always run. A deploy moves new files in (new inode),
// an edit changes the modification time, and either brings back the full check.
// What it does not catch, by design: a same-size edit that also restores the file's modification
// time and keeps its inode. That needs deliberate tampering, not a deploy or an editor.
struct FileStamp {
    uint64_t dev = 0, ino = 0, size = 0;
    int64_t mtime_ns = 0;
    bool operator==(const FileStamp& o) const {
        return dev == o.dev && ino == o.ino && size == o.size && mtime_ns == o.mtime_ns;
    }
};

std::optional<FileStamp> stamp_of(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return std::nullopt;   // follows symlinks: the real file
    FileStamp f;
    f.dev = static_cast<uint64_t>(st.st_dev);
    f.ino = static_cast<uint64_t>(st.st_ino);
    f.size = static_cast<uint64_t>(st.st_size);
    // st_mtim is Linux's spelling; macOS calls it st_mtimespec, and MSVC's stat keeps whole seconds
    // only, so on Windows the modification time comes from the file time (100 ns).
#if defined(__APPLE__)
    f.mtime_ns = static_cast<int64_t>(st.st_mtimespec.tv_sec) * 1000000000LL + st.st_mtimespec.tv_nsec;
#elif defined(_WIN32)
    std::error_code error;
    const auto writeTime = std::filesystem::last_write_time(path, error);
    if (error) return std::nullopt;
    f.mtime_ns = static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(writeTime.time_since_epoch()).count());
#else
    f.mtime_ns = static_cast<int64_t>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
#endif
    return f;
}

constexpr const char* kReceiptTag = "kelvin-verified-v1";

std::string receipt_line(const ShardMeta& m, const FileStamp& src, const FileStamp& shard) {
    std::ostringstream o;
    o << kReceiptTag << ' ' << m.extractor_hash << ' ' << m.content_hash << ' ' << m.source_size
      << ' ' << src.dev << ' ' << src.ino << ' ' << src.size << ' ' << src.mtime_ns << ' '
      << shard.dev << ' ' << shard.ino << ' ' << shard.size << ' ' << shard.mtime_ns;
    return o.str();
}

// True when <shard>.verified says this exact source and shard already passed the full check.
bool receipt_matches(const std::string& shard, const std::string& ndjson, const ShardMeta& m) {
    std::ifstream in(shard + ".verified");
    if (!in) return false;
    std::string line;
    std::getline(in, line);
    const auto src = stamp_of(ndjson);
    const auto sh = stamp_of(shard);
    return src && sh && line == receipt_line(m, *src, *sh);
}

// Written after a full check passes. A receipt that cannot be written costs only a full check on
// the next load, so it is reported, not fatal; it is written to a temporary name and renamed, so
// a half-written receipt is never read.
void write_receipt(const std::string& shard, const std::string& ndjson, const ShardMeta& m) {
    const auto src = stamp_of(ndjson);
    const auto sh = stamp_of(shard);
    if (!src || !sh) {
        std::cerr << "[kelvin] no verification receipt for " << shard
                  << ": cannot stat the shard or its source" << std::endl;
        return;
    }
    const std::string tmp = shard + ".verified.tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << receipt_line(m, *src, *sh) << '\n';
        if (!out) {
            std::cerr << "[kelvin] could not write the verification receipt " << tmp
                      << "; the next load re-verifies " << ndjson << " in full" << std::endl;
            std::remove(tmp.c_str());
            return;
        }
    }
    if (std::rename(tmp.c_str(), (shard + ".verified").c_str()) != 0) {
        std::cerr << "[kelvin] could not install the verification receipt for " << shard
                  << "; the next load re-verifies " << ndjson << " in full" << std::endl;
        std::remove(tmp.c_str());
    }
}

// The cheap checks every load runs, receipt or not: extractor code and source size.
std::optional<std::string> cheap_stale_reason(const ShardMeta& meta, const std::string& ndjson) {
    if (meta.extractor_hash != extractor_version())
        return std::string("it was built by different extractor code");
    const auto src = stamp_of(ndjson);
    if (!src) return "its source " + ndjson + " cannot be opened";
    if (src->size != meta.source_size)
        return "its source " + ndjson + " is " + std::to_string(src->size) +
               " bytes but the shard was built from " + std::to_string(meta.source_size);
    return std::nullopt;
}
template <class Row, class Build, class Read, class Write>
Shard<Row> load_or_build(const std::string& ndjson, const std::string& shard,
                         bool has_cache, bool quiet, const char* fam_name, Build build, Read read,
                         Write write) {
    if (!has_cache) return build(ndjson, nullptr);  // in-memory, no persistence

    // Why the cached shard is not used, said with the rebuild: a rebuild over a multi-GB
    // catalogue takes minutes, and a cache that was MEANT to match (a deploy links it in) must
    // not cost those minutes without saying which check it failed.
    std::optional<Shard<Row>> prev;
    std::string why = "there is no cached shard at " + shard;
    if (file_exists(shard)) {
        try {
            prev = read(shard);
        } catch (const std::exception& e) {
            prev.reset();  // corrupt/old-format shard -> rebuild from scratch
            why = "the cached shard " + shard + " cannot be read (" + e.what() + ")";
        }
    }
    if (prev) {
        std::optional<std::string> stale = cheap_stale_reason(prev->meta, ndjson);
        if (!stale && receipt_matches(shard, ndjson, prev->meta)) return std::move(*prev);
        if (!stale) stale = shard_stale_reason(prev->meta, ndjson);   // the full, streamed check
        if (!stale) {
            write_receipt(shard, ndjson, prev->meta);
            return std::move(*prev);
        }
        why = "the cached shard " + shard + " is stale: " + *stale;
    }

    if (!quiet)
        std::cerr << "[kelvin] (re)building " << fam_name << " index from " << ndjson
                  << " because " << why << std::endl;
    Shard<Row> s = build(ndjson, prev ? &*prev : nullptr);
    write(shard, s);
    write_receipt(shard, ndjson, s.meta);   // built from this very source: verified by construction
    return s;
}
}  // namespace

const Shard<MosfetRow>& Engine::mosfet_shard() {
    if (!mosfet_)
        mosfet_ = load_or_build<MosfetRow>(
            ndjson_path(Family::Mosfet), shard_path(Family::Mosfet), !cache_dir_.empty(), quiet_,
            "mosfet",
            [](const std::string& p, const Shard<MosfetRow>* pv) { return build_mosfet_shard(p, pv); },
            [](const std::string& p) { return read_mosfet_shard(p); },
            [](const std::string& p, const Shard<MosfetRow>& s) { write_shard(p, s); });
    return *mosfet_;
}
const Shard<DiodeRow>& Engine::diode_shard() {
    if (!diode_)
        diode_ = load_or_build<DiodeRow>(
            ndjson_path(Family::Diode), shard_path(Family::Diode), !cache_dir_.empty(), quiet_,
            "diode",
            [](const std::string& p, const Shard<DiodeRow>* pv) { return build_diode_shard(p, pv); },
            [](const std::string& p) { return read_diode_shard(p); },
            [](const std::string& p, const Shard<DiodeRow>& s) { write_shard(p, s); });
    return *diode_;
}
const Shard<CapacitorRow>& Engine::capacitor_shard() {
    if (!capacitor_)
        capacitor_ = load_or_build<CapacitorRow>(
            ndjson_path(Family::Capacitor), shard_path(Family::Capacitor), !cache_dir_.empty(),
            quiet_, "capacitor",
            [](const std::string& p, const Shard<CapacitorRow>* pv) {
                return build_capacitor_shard(p, pv);
            },
            [](const std::string& p) { return read_capacitor_shard(p); },
            [](const std::string& p, const Shard<CapacitorRow>& s) { write_shard(p, s); });
    return *capacitor_;
}
const Shard<ResistorRow>& Engine::resistor_shard() {
    if (!resistor_)
        resistor_ = load_or_build<ResistorRow>(
            ndjson_path(Family::Resistor), shard_path(Family::Resistor), !cache_dir_.empty(),
            quiet_, "resistor",
            [](const std::string& p, const Shard<ResistorRow>* pv) {
                return build_resistor_shard(p, pv);
            },
            [](const std::string& p) { return read_resistor_shard(p); },
            [](const std::string& p, const Shard<ResistorRow>& s) { write_shard(p, s); });
    return *resistor_;
}
const Shard<ControllerRow>& Engine::controller_shard() {
    if (!controller_)
        controller_ = load_or_build<ControllerRow>(
            ndjson_path(Family::Controller), shard_path(Family::Controller), !cache_dir_.empty(),
            quiet_, "controller",
            [](const std::string& p, const Shard<ControllerRow>* pv) {
                return build_controller_shard(p, pv);
            },
            [](const std::string& p) { return read_controller_shard(p); },
            [](const std::string& p, const Shard<ControllerRow>& s) { write_shard(p, s); });
    return *controller_;
}

const Shard<IgbtRow>& Engine::igbt_shard() {
    if (!igbt_)
        igbt_ = load_or_build<IgbtRow>(
            ndjson_path(Family::Igbt), shard_path(Family::Igbt), !cache_dir_.empty(), quiet_, "igbt",
            [](const std::string& p, const Shard<IgbtRow>* pv) { return build_igbt_shard(p, pv); },
            [](const std::string& p) { return read_igbt_shard(p); },
            [](const std::string& p, const Shard<IgbtRow>& s) { write_shard(p, s); });
    return *igbt_;
}
const Shard<BjtRow>& Engine::bjt_shard() {
    if (!bjt_)
        bjt_ = load_or_build<BjtRow>(
            ndjson_path(Family::Bjt), shard_path(Family::Bjt), !cache_dir_.empty(), quiet_, "bjt",
            [](const std::string& p, const Shard<BjtRow>* pv) { return build_bjt_shard(p, pv); },
            [](const std::string& p) { return read_bjt_shard(p); },
            [](const std::string& p, const Shard<BjtRow>& s) { write_shard(p, s); });
    return *bjt_;
}
const Shard<VaristorRow>& Engine::varistor_shard() {
    if (!varistor_)
        varistor_ = load_or_build<VaristorRow>(
            ndjson_path(Family::Varistor), shard_path(Family::Varistor), !cache_dir_.empty(), quiet_,
            "varistor",
            [](const std::string& p, const Shard<VaristorRow>* pv) {
                return build_varistor_shard(p, pv);
            },
            [](const std::string& p) { return read_varistor_shard(p); },
            [](const std::string& p, const Shard<VaristorRow>& s) { write_shard(p, s); });
    return *varistor_;
}
const Shard<MagneticRow>& Engine::magnetic_shard() {
    if (!magnetic_)
        magnetic_ = load_or_build<MagneticRow>(
            ndjson_path(Family::Magnetic), shard_path(Family::Magnetic), !cache_dir_.empty(), quiet_,
            "magnetic",
            [](const std::string& p, const Shard<MagneticRow>* pv) {
                return build_magnetic_shard(p, pv);
            },
            [](const std::string& p) { return read_magnetic_shard(p); },
            [](const std::string& p, const Shard<MagneticRow>& s) { write_shard(p, s); });
    return *magnetic_;
}

const Shard<AnalogRow>& Engine::analog_shard() {
    if (!analog_)
        analog_ = load_or_build<AnalogRow>(
            ndjson_path(Family::Analog), shard_path(Family::Analog), !cache_dir_.empty(), quiet_,
            "analog",
            [](const std::string& p, const Shard<AnalogRow>* pv) { return build_analog_shard(p, pv); },
            [](const std::string& p) { return read_analog_shard(p); },
            [](const std::string& p, const Shard<AnalogRow>& s) { write_shard(p, s); });
    return *analog_;
}
const Shard<TimingRow>& Engine::timing_shard() {
    if (!timing_)
        timing_ = load_or_build<TimingRow>(
            ndjson_path(Family::Timing), shard_path(Family::Timing), !cache_dir_.empty(), quiet_,
            "timing",
            [](const std::string& p, const Shard<TimingRow>* pv) { return build_timing_shard(p, pv); },
            [](const std::string& p) { return read_timing_shard(p); },
            [](const std::string& p, const Shard<TimingRow>& s) { write_shard(p, s); });
    return *timing_;
}

const Shard<ConnectorRow>& Engine::connector_shard() {
    if (!connector_)
        connector_ = load_or_build<ConnectorRow>(
            ndjson_path(Family::Connector), shard_path(Family::Connector), !cache_dir_.empty(),
            quiet_, "connector",
            [](const std::string& p, const Shard<ConnectorRow>* pv) {
                return build_connector_shard(p, pv);
            },
            [](const std::string& p) { return read_connector_shard(p); },
            [](const std::string& p, const Shard<ConnectorRow>& s) { write_shard(p, s); });
    return *connector_;
}

ShardMeta Engine::load_shard_bytes(const std::string& family, const std::string& bytes) {
    Family f = family_from_string(family);
    switch (f) {
        case Family::Mosfet: mosfet_ = deserialize_mosfet_shard(bytes); return mosfet_->meta;
        case Family::Diode: diode_ = deserialize_diode_shard(bytes); return diode_->meta;
        case Family::Capacitor:
            capacitor_ = deserialize_capacitor_shard(bytes); return capacitor_->meta;
        case Family::Resistor: resistor_ = deserialize_resistor_shard(bytes); return resistor_->meta;
        case Family::Controller:
            controller_ = deserialize_controller_shard(bytes); return controller_->meta;
        case Family::Igbt: igbt_ = deserialize_igbt_shard(bytes); return igbt_->meta;
        case Family::Bjt: bjt_ = deserialize_bjt_shard(bytes); return bjt_->meta;
        case Family::Varistor: varistor_ = deserialize_varistor_shard(bytes); return varistor_->meta;
        case Family::Magnetic: magnetic_ = deserialize_magnetic_shard(bytes); return magnetic_->meta;
        case Family::Analog: analog_ = deserialize_analog_shard(bytes); return analog_->meta;
        case Family::Timing: timing_ = deserialize_timing_shard(bytes); return timing_->meta;
        case Family::Connector: connector_ = deserialize_connector_shard(bytes); return connector_->meta;
    }
    throw InvalidOptions("unknown family");
}

ShardMeta Engine::load_curve_shard_bytes(const std::string& family, const std::string& bytes) {
    Family f = family_from_string(family);
    auto attach = [&](auto& shard) -> ShardMeta {
        if (!shard)
            throw InvalidOptions(std::string("load the ") + family_name(f) +
                                 " base shard before its curve shard");
        attach_curve_shard(*shard, bytes);
        return shard->meta;
    };
    switch (f) {
        case Family::Mosfet: return attach(mosfet_);
        case Family::Diode: return attach(diode_);
        case Family::Capacitor: return attach(capacitor_);
        case Family::Magnetic: return attach(magnetic_);
        case Family::Connector: return attach(connector_);
        default:
            throw InvalidOptions(std::string(family_name(f)) + " has no curve shard");
    }
}

ShardMeta Engine::build_index(const std::string& family) {
    Family f = family_from_string(family);
    switch (f) {
        case Family::Mosfet: mosfet_.reset(); return mosfet_shard().meta;
        case Family::Diode: diode_.reset(); return diode_shard().meta;
        case Family::Capacitor: capacitor_.reset(); return capacitor_shard().meta;
        case Family::Resistor: resistor_.reset(); return resistor_shard().meta;
        case Family::Controller: controller_.reset(); return controller_shard().meta;
        case Family::Igbt: igbt_.reset(); return igbt_shard().meta;
        case Family::Bjt: bjt_.reset(); return bjt_shard().meta;
        case Family::Varistor: varistor_.reset(); return varistor_shard().meta;
        case Family::Magnetic: magnetic_.reset(); return magnetic_shard().meta;
        case Family::Analog: analog_.reset(); return analog_shard().meta;
        case Family::Timing: timing_.reset(); return timing_shard().meta;
        case Family::Connector: connector_.reset(); return connector_shard().meta;
    }
    throw InvalidOptions("unknown family");
}

namespace {
// v23: a family with curves has its curve shard beside the base, as one pair.
bool family_has_curves(Family f) {
    switch (f) {
        case Family::Mosfet: case Family::Diode: case Family::Capacitor: case Family::Magnetic:
        case Family::Connector: return true;
        default: return false;
    }
}
}  // namespace

void Engine::publish_index(const std::string& family) {
    Family f = family_from_string(family);
    const std::string from = shard_path(f), to = published_shard_path(f);
    if (from == to) return;
    // Renamed, never copied into place: a reader sees the whole old file or the whole new one,
    // and the cache copy, not wanted in a deploy tree, is gone (ABT #3942).
    auto move = [](const std::string& src, const std::string& dst) {
        if (!file_exists(src))
            throw DataError(src, 0, "kelvin: built shard is missing; cannot publish it");
        std::error_code error;
        std::filesystem::rename(src, dst, error);
        if (error)
            throw DataError(dst, 0, "kelvin: cannot install the published shard: " + error.message());
    };
    // Curves first, as write_shard does. The two renames are not one step: a reader between them
    // finds the old base with the new curves and refuses the pair by its build ids.
    if (family_has_curves(f)) move(curve_shard_path(from), curve_shard_path(to));
    move(from, to);
}

void Engine::seed_index_from_published(const std::string& family) {
    Family f = family_from_string(family);
    const std::string published = published_shard_path(f), cache = shard_path(f);
    if (published == cache || !file_exists(published)) return;
    auto copy = [](const std::string& src, const std::string& dst) {
        std::error_code error;
        std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, error);
        if (error) throw DataError(dst, 0, "kelvin: cannot copy " + src + ": " + error.message());
    };
    // Copies, not links: the published pair stays whole until publish_index replaces it. A pair
    // that does not fit together (no curve shard, or another build's) is copied as it is: the
    // build then says why it cannot use it and starts from scratch.
    if (family_has_curves(f) && file_exists(curve_shard_path(published)))
        copy(curve_shard_path(published), curve_shard_path(cache));
    copy(published, cache);
}

json Engine::select(const std::string& category, const json& req, const json& options) {
    Family f = family_from_string(category);
    size_t max_cand = opt_size(options, "maxCandidates", kDefaultMaxCandidates);
    // Optional manufacturer controls (settings today, GUI-wired later; default
    // off = parity-locked to the Python selector). maxManufacturerFraction caps
    // any one vendor's share of the result; manufacturerAllowlist restricts to
    // named vendors (substring, case-insensitive).
    MfrPolicy mfr;
    if (auto frac = opt_num(options, "maxManufacturerFraction")) mfr.max_frac = *frac;
    if (options.contains("manufacturerAllowlist") && options.at("manufacturerAllowlist").is_array())
        for (const auto& m : options.at("manufacturerAllowlist"))
            if (m.is_string()) mfr.allowlist.push_back(norm_mfr(m.get<std::string>()));
    // Envelopes require the source NDJSON (the record fetcher). With no data dir (the browser /
    // preloaded-shard path) candidates carry only shard data + the record's byte span; the caller
    // fetches the chosen record itself (HTTP Range).
    bool include_env = opt_bool(options, "includeEnvelope", true) && !data_dir_.empty();

    // Timing and analog ICs (owner-approved 2026-11-15): requirement-gated, evidence-ranked.
    if (f == Family::Timing) {
        TimingConstraints c = timing_constraints(req);
        c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
        if (opt_str(options, "tiebreaker"))
            throw InvalidOptions("timing has one order (fewest UNVERIFIED, nearest frequency, "
                                 "tightest stability, smallest board area): no tiebreaker option");
        const Shard<TimingRow>& sh = timing_shard();
        std::optional<FileRecordFetcher> fetch;
        if (include_env) fetch.emplace(ndjson_path(Family::Timing), sh.meta.source_size);
        return select_timing(sh, c, max_cand, include_env ? &*fetch : nullptr, mfr);
    }
    if (f == Family::Analog) {
        AnalogConstraints c = analog_constraints(req);
        c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
        if (opt_str(options, "tiebreaker"))
            throw InvalidOptions("analog has one order (fewest UNVERIFIED, the type's key figure, "
                                 "smallest board area): no tiebreaker option");
        const Shard<AnalogRow>& sh = analog_shard();
        std::optional<FileRecordFetcher> fetch;
        if (include_env) fetch.emplace(ndjson_path(Family::Analog), sh.meta.source_size);
        return select_analog(sh, c, max_cand, include_env ? &*fetch : nullptr, mfr);
    }
    if (f == Family::Connector) {
        ConnectorConstraints c = connector_constraints(req);
        c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
        ConnectorTiebreaker tb = ConnectorTiebreaker::HighestCurrentMargin;
        if (auto s = opt_str(options, "tiebreaker")) tb = connector_tiebreaker_from_string(*s);
        const Shard<ConnectorRow>& sh = connector_shard();
        std::optional<FileRecordFetcher> fetch;
        if (include_env) fetch.emplace(ndjson_path(Family::Connector), sh.meta.source_size);
        return select_connector(sh, c, tb, max_cand, include_env ? &*fetch : nullptr, mfr);
    }
    if (f == Family::Mosfet) {
        auto op_fsw = op_fsw_of(options);
        MosfetConstraints c = mosfet_constraints(req, op_fsw);
        // Optional gate-charge ceiling (Heaviside assemble.py's qg_max =
        // 0.02*pout/(10*fsw)); absent -> stays INFINITY (kirchhoff_fill's no-limit).
        if (auto v = opt_num(options, "qgMax")) c.qg_max = *v;
        if (options.contains("technologyAllowed") && options.at("technologyAllowed").is_array()) {
            c.technology_allowed.clear();
            for (const auto& t : options.at("technologyAllowed"))
                if (t.is_string()) c.technology_allowed.insert(t.get<std::string>());
        }
        c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
        // ABT #2508: a multi-die part is offered only when the request asks for one.
        c.allow_multi_die = opt_bool(options, "allowMultiDie", false);
        // Gross over-rating: flagged on every recommendation served, ranked as a tier except
        // under the operating-point loss and the Vds / Id margin rankings (owner 2026-11-14).
        c.over_rating_tier = true;
        // Optional real operating-point override (KH-mode loss ranking on measured stresses).
        if (options.contains("operatingPoint")) {
            const json& op = options.at("operatingPoint");
            auto i = opt_num(op, "iRms"), v = opt_num(op, "vds"), d = opt_num(op, "duty"),
                 fq = opt_num(op, "fsw");
            if (i && v && d && fq) { c.op_i_rms = i; c.op_vds = v; c.op_duty = d; c.op_fsw = fq; }
        }
        // The converter operating point for lowest_operating_point_loss (owner 2026-11-14).
        // Every value is the caller's: nothing is defaulted — an absent gate drive leaves the
        // switching / gate terms UNVERIFIED, an absent Tj leaves Rds(on) at its stated basis.
        if (options.contains("lossOperatingPoint")) {
            const json& op = options.at("lossOperatingPoint");
            if (!op.is_object()) throw InvalidOptions("lossOperatingPoint must be an object");
            LossOperatingPoint lo;
            auto pos = opt_str(op, "position");
            if (!pos) throw InvalidOptions("lossOperatingPoint.position is required (buckHighSide)");
            lo.position = switch_position_from_string(*pos);
            // A key that is present must be a number (null = not given): a string "10" is
            // refused, not silently read as absent.
            auto num = [&](const char* k) -> std::optional<double> {
                if (!op.contains(k) || op.at(k).is_null()) return std::nullopt;
                if (!op.at(k).is_number())
                    throw InvalidOptions(std::string("lossOperatingPoint.") + k + " must be a number");
                return op.at(k).get<double>();
            };
            auto need = [&](const char* k) {
                auto v = num(k);
                if (!v) throw InvalidOptions(std::string("lossOperatingPoint.") + k + " is required");
                return *v;
            };
            lo.vin = need("inputVoltage");
            lo.iout = need("outputCurrent");
            lo.fsw = need("switchingFrequency");
            lo.duty = num("dutyCycle");
            lo.vout = num("outputVoltage");
            lo.ripple_pp = num("inductorRippleCurrent");
            lo.vdrive = num("gateDriveVoltage");
            lo.idrive = num("gateDriveCurrent");
            lo.tj = num("junctionTemperature");
            lo.validate();
            c.loss_op = lo;
        }
        if (options.contains("priceQuantity") && !options.at("priceQuantity").is_null()) {
            const json& q = options.at("priceQuantity");
            if (!q.is_number() || !(q.get<double>() > 0))
                throw InvalidOptions("priceQuantity must be a positive number");
            c.price_quantity = q.get<double>();
        }
        MosfetTiebreaker tb;
        if (auto s = opt_str(options, "tiebreaker")) tb = mosfet_tiebreaker_from_string(*s);
        else if (c.loss_op) tb = MosfetTiebreaker::LowestOperatingPointLoss;
        else tb = c.op_fsw.has_value() ? MosfetTiebreaker::LowestTotalLoss
                                       : MosfetTiebreaker::LowestRdsOn;
        const Shard<MosfetRow>& sh = mosfet_shard();
        std::optional<FileRecordFetcher> fetch;
        if (include_env) fetch.emplace(ndjson_path(Family::Mosfet), sh.meta.source_size);
        return select_mosfet(sh, c, tb, max_cand, include_env ? &*fetch : nullptr, mfr);
    }
    if (f == Family::Diode) {
        DiodeConstraints c = diode_constraints(req);
        c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
        if (auto q = opt_num(options, "qrrMax")) c.qrr_max = q;
        // Gross over-rating: flagged on every recommendation served, ranked as a tier except
        // under the operating-point loss and the Vrrm / If margin rankings (owner 2026-11-14).
        c.over_rating_tier = true;
        // The converter operating point for lowest_operating_point_loss (owner 2026-11-14).
        // Every value is the caller's, nothing defaulted. A key that belongs to another
        // family's operating point (gateDriveVoltage ...) is refused, not ignored.
        if (options.contains("lossOperatingPoint")) {
            const json& op = options.at("lossOperatingPoint");
            if (!op.is_object()) throw InvalidOptions("lossOperatingPoint must be an object");
            static const std::set<std::string> kKeys = {
                "position",           "inputVoltage",          "outputVoltage", "dutyCycle",
                "outputCurrent",      "switchingFrequency",    "inductorRippleCurrent",
                "junctionTemperature"};
            for (const auto& [k, v] : op.items())
                if (!kKeys.count(k))
                    throw InvalidOptions("lossOperatingPoint." + k + " does not apply to a diode");
            DiodeLossOperatingPoint lo;
            auto pos = opt_str(op, "position");
            if (!pos) throw InvalidOptions("lossOperatingPoint.position is required (buckFreewheel)");
            lo.position = diode_position_from_string(*pos);
            auto num = [&](const char* k) -> std::optional<double> {
                if (!op.contains(k) || op.at(k).is_null()) return std::nullopt;
                if (!op.at(k).is_number())
                    throw InvalidOptions(std::string("lossOperatingPoint.") + k + " must be a number");
                return op.at(k).get<double>();
            };
            auto need = [&](const char* k) {
                auto v = num(k);
                if (!v) throw InvalidOptions(std::string("lossOperatingPoint.") + k + " is required");
                return *v;
            };
            lo.vin = need("inputVoltage");
            lo.iout = need("outputCurrent");
            lo.fsw = need("switchingFrequency");
            lo.duty = num("dutyCycle");
            lo.vout = num("outputVoltage");
            lo.ripple_pp = num("inductorRippleCurrent");
            lo.tj = num("junctionTemperature");
            lo.validate();
            c.loss_op = lo;
        }
        if (options.contains("priceQuantity") && !options.at("priceQuantity").is_null()) {
            const json& q = options.at("priceQuantity");
            if (!q.is_number() || !(q.get<double>() > 0))
                throw InvalidOptions("priceQuantity must be a positive number");
            c.price_quantity = q.get<double>();
        }
        DiodeTiebreaker tb = c.loss_op ? DiodeTiebreaker::LowestOperatingPointLoss
                                       : DiodeTiebreaker::LowestVf;
        if (auto s = opt_str(options, "tiebreaker")) tb = diode_tiebreaker_from_string(*s);
        const Shard<DiodeRow>& sh = diode_shard();
        std::optional<FileRecordFetcher> fetch;
        if (include_env) fetch.emplace(ndjson_path(Family::Diode), sh.meta.source_size);
        return select_diode(sh, c, tb, max_cand, include_env ? &*fetch : nullptr, mfr);
    }
    if (f == Family::Capacitor) {
        CapacitorConstraints c = capacitor_constraints(req);
        c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
        // Optional absolute capacitance-window override (Heaviside assemble.py's
        // 0.8x..10x target); absent -> the req-derived cnom..kCapOversizeMax window.
        if (auto v = opt_num(options, "capacitanceMin")) c.capacitance_min = *v;
        if (auto v = opt_num(options, "capacitanceMax")) c.capacitance_max = *v;
        if (options.contains("technologyAllowed") && options.at("technologyAllowed").is_array()) {
            for (const auto& t : options.at("technologyAllowed"))
                if (t.is_string()) c.technology_allowed.insert(t.get<std::string>());
        }
        // Gross over-rating: flagged on every recommendation served, ranked as a tier except
        // under the operating-point loss and the voltage / ripple margin rankings (owner
        // 2026-11-14, as for MOSFETs).
        c.over_rating_tier = true;
        // The converter operating point for lowest_operating_point_loss (owner 2026-11-14).
        // Every value is the caller's: nothing is defaulted.
        if (options.contains("lossOperatingPoint")) {
            const json& op = options.at("lossOperatingPoint");
            if (!op.is_object()) throw InvalidOptions("lossOperatingPoint must be an object");
            CapacitorOperatingPoint lo;
            auto pos = opt_str(op, "position");
            if (!pos)
                throw InvalidOptions("lossOperatingPoint.position is required (buckOutput or buckInput)");
            lo.position = capacitor_position_from_string(*pos);
            // A key that is present must be a number (null = not given).
            auto num = [&](const char* k) -> std::optional<double> {
                if (!op.contains(k) || op.at(k).is_null()) return std::nullopt;
                if (!op.at(k).is_number())
                    throw InvalidOptions(std::string("lossOperatingPoint.") + k + " must be a number");
                return op.at(k).get<double>();
            };
            auto need = [&](const char* k) {
                auto v = num(k);
                if (!v) throw InvalidOptions(std::string("lossOperatingPoint.") + k + " is required");
                return *v;
            };
            lo.vin = need("inputVoltage");
            lo.vout = need("outputVoltage");
            lo.iout = need("outputCurrent");
            lo.fsw = need("switchingFrequency");
            lo.ripple_pp = num("inductorRippleCurrent");
            lo.max_ripple_v = num("maxRippleVoltage");
            lo.ambient = num("ambientTemperature");
            lo.validate();
            c.loss_op = lo;
        }
        if (options.contains("priceQuantity") && !options.at("priceQuantity").is_null()) {
            const json& q = options.at("priceQuantity");
            if (!q.is_number() || !(q.get<double>() > 0))
                throw InvalidOptions("priceQuantity must be a positive number");
            c.price_quantity = q.get<double>();
        }
        CapacitorTiebreaker tb = c.loss_op ? CapacitorTiebreaker::LowestOperatingPointLoss
                                           : CapacitorTiebreaker::LowestEsr;
        if (auto s = opt_str(options, "tiebreaker")) tb = capacitor_tiebreaker_from_string(*s);
        const Shard<CapacitorRow>& sh = capacitor_shard();
        std::optional<FileRecordFetcher> fetch;
        if (include_env) fetch.emplace(ndjson_path(Family::Capacitor), sh.meta.source_size);
        return select_capacitor(sh, c, tb, max_cand, include_env ? &*fetch : nullptr, mfr);
    }
    if (f == Family::Resistor) {
        ResistorConstraints c = resistor_constraints(req);
        // Optional tighter value/tolerance windows (Heaviside assemble.py uses
        // max_value_deviation=0.05, max_tolerance=0.01); absent -> resistor_constraints' values
        // (the kirchhoff_fill 0.2 deviation; the requirement's tolerance, or no tolerance limit
        // when it states none, ABT #3693).
        if (auto v = opt_num(options, "maxValueDeviation")) c.max_value_deviation = *v;
        if (auto v = opt_num(options, "maxTolerance")) c.max_tolerance = *v;
        c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
        const Shard<ResistorRow>& sh = resistor_shard();
        std::optional<FileRecordFetcher> fetch;
        if (include_env) fetch.emplace(ndjson_path(Family::Resistor), sh.meta.source_size);
        return select_resistor(sh, c, max_cand, include_env ? &*fetch : nullptr, mfr);
    }
    if (f == Family::Igbt) {
        IgbtConstraints c = igbt_constraints(req);
        c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
        IgbtTiebreaker tb = IgbtTiebreaker::LowestVceSat;
        if (auto s = opt_str(options, "tiebreaker")) tb = igbt_tiebreaker_from_string(*s);
        const Shard<IgbtRow>& sh = igbt_shard();
        std::optional<FileRecordFetcher> fetch;
        if (include_env) fetch.emplace(ndjson_path(Family::Igbt), sh.meta.source_size);
        return select_igbt(sh, c, tb, max_cand, include_env ? &*fetch : nullptr, mfr);
    }
    if (f == Family::Bjt) {
        BjtConstraints c = bjt_constraints(req);
        c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
        // A dual is offered only when the request asks for one (as the MOSFET, ABT #2508).
        c.allow_multi_die = opt_bool(options, "allowMultiDie", false);
        BjtTiebreaker tb = BjtTiebreaker::HighestHfe;
        if (auto s = opt_str(options, "tiebreaker")) tb = bjt_tiebreaker_from_string(*s);
        const Shard<BjtRow>& sh = bjt_shard();
        std::optional<FileRecordFetcher> fetch;
        if (include_env) fetch.emplace(ndjson_path(Family::Bjt), sh.meta.source_size);
        return select_bjt(sh, c, tb, max_cand, include_env ? &*fetch : nullptr, mfr);
    }
    if (f == Family::Varistor) {
        VaristorConstraints c = varistor_constraints(req);
        c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
        VaristorTiebreaker tb = VaristorTiebreaker::LowestClampingVoltage;
        if (auto s = opt_str(options, "tiebreaker")) tb = varistor_tiebreaker_from_string(*s);
        const Shard<VaristorRow>& sh = varistor_shard();
        std::optional<FileRecordFetcher> fetch;
        if (include_env) fetch.emplace(ndjson_path(Family::Varistor), sh.meta.source_size);
        return select_varistor(sh, c, tb, max_cand, include_env ? &*fetch : nullptr, mfr);
    }
    if (f == Family::Magnetic) {
        MagneticConstraints c = magnetic_constraints(req);
        // Operating-point currents may be supplied out-of-band (they are not in the magnetic
        // designRequirements block): options.operatingPoint {peakCurrent, rmsCurrent}. Absent ->
        // those ranking terms stay neutral (the part is still ranked by inductance closeness).
        if (options.contains("operatingPoint")) {
            const json& op = options.at("operatingPoint");
            if (auto p = opt_num(op, "peakCurrent")) c.peak_current = p;
            if (auto r = opt_num(op, "rmsCurrent")) c.rms_current = r;
        }
        if (auto p = opt_num(options, "peakCurrent")) c.peak_current = p;
        if (auto r = opt_num(options, "rmsCurrent")) c.rms_current = r;
        // The converter operating point for lowest_operating_point_loss (owner 2026-11-14).
        // Every value is the caller's; nothing is defaulted.
        if (options.contains("lossOperatingPoint") && !options.at("lossOperatingPoint").is_null()) {
            const json& op = options.at("lossOperatingPoint");
            if (!op.is_object()) throw InvalidOptions("lossOperatingPoint must be an object");
            InductorOperatingPoint lo;
            auto pos = opt_str(op, "position");
            if (!pos) throw InvalidOptions("lossOperatingPoint.position is required (buckInductor)");
            lo.position = inductor_position_from_string(*pos);
            // The conduction mode decides the inductance gate (owner 2026-11-14): required,
            // never defaulted.
            auto mode = opt_str(op, "conductionMode");
            if (!mode)
                throw InvalidOptions("lossOperatingPoint.conductionMode is required (ccm, dcm or "
                                     "crm)");
            lo.mode = conduction_mode_from_string(*mode);
            // A key that is present must be a number (null = not given).
            auto num = [&](const char* k) -> std::optional<double> {
                if (!op.contains(k) || op.at(k).is_null()) return std::nullopt;
                if (!op.at(k).is_number())
                    throw InvalidOptions(std::string("lossOperatingPoint.") + k + " must be a number");
                return op.at(k).get<double>();
            };
            auto need = [&](const char* k) {
                auto v = num(k);
                if (!v) throw InvalidOptions(std::string("lossOperatingPoint.") + k + " is required");
                return *v;
            };
            lo.vin = need("inputVoltage");
            lo.vout = need("outputVoltage");
            lo.iout = need("outputCurrent");
            lo.fsw = num("switchingFrequency");
            lo.vin_min = num("minimumInputVoltage");
            lo.window_min_l = num("minimumInductance");
            lo.window_max_l = num("maximumInductance");
            lo.ambient = num("ambientTemperature");
            lo.validate();
            c.loss_op = lo;
        }
        if (options.contains("priceQuantity") && !options.at("priceQuantity").is_null()) {
            const json& q = options.at("priceQuantity");
            if (!q.is_number() || !(q.get<double>() > 0))
                throw InvalidOptions("priceQuantity must be a positive number");
            c.price_quantity = q.get<double>();
        }
        c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
        MagneticTiebreaker tb = MagneticTiebreaker::BestFit;
        if (auto s = opt_str(options, "tiebreaker")) tb = magnetic_tiebreaker_from_string(*s);
        else if (c.loss_op) tb = MagneticTiebreaker::LowestOperatingPointLoss;
        const Shard<MagneticRow>& sh = magnetic_shard();
        std::optional<FileRecordFetcher> fetch;
        if (include_env) fetch.emplace(ndjson_path(Family::Magnetic), sh.meta.source_size);
        if (tb == MagneticTiebreaker::LowestOperatingPointLoss)
            return select_magnetic_op_loss(sh, c, max_cand, include_env ? &*fetch : nullptr, mfr);
        return select_magnetic(sh, c, max_cand, include_env ? &*fetch : nullptr, mfr);
    }
    // controller
    auto topo = opt_str(options, "topology");
    auto vin = opt_num(options, "inputVoltage");
    auto fsw = op_fsw_of(options);
    if (!topo || !vin || !fsw)
        throw InvalidOptions(
            "controller select needs options.topology + inputVoltage + switchingFrequency");
    ControllerConstraints c = controller_constraints(req, *topo, *vin, *fsw);
    // Optional integrated-FET filter (Heaviside assemble.py passes integrated_fet=False
    // for discrete-switch designs); absent -> nullopt = don't-care (kirchhoff_fill).
    if (options.contains("integratedFet") && options.at("integratedFet").is_boolean())
        c.integrated_fet = options.at("integratedFet").get<bool>();
    c.exclude_discontinued = opt_bool(options, "excludeDiscontinued", true);
    const Shard<ControllerRow>& sh = controller_shard();
    std::optional<FileRecordFetcher> fetch;
    if (include_env) fetch.emplace(ndjson_path(Family::Controller), sh.meta.source_size);
    return select_controller(sh, c, max_cand, include_env ? &*fetch : nullptr, mfr);
}

json Engine::browse(const std::string& category, const json& query) {
    Family f = family_from_string(category);
    // Browser path guard: with no data dir a shard can only come from load_shard_bytes, so an
    // unloaded family is a caller error, not a build trigger (the *_shard() getters would try
    // to read "/<family>.ndjson" and produce a misleading DataError).
    if (data_dir_.empty()) {
        bool loaded = (f == Family::Mosfet && mosfet_) || (f == Family::Diode && diode_) ||
                      (f == Family::Capacitor && capacitor_) ||
                      (f == Family::Resistor && resistor_) ||
                      (f == Family::Controller && controller_) || (f == Family::Igbt && igbt_) ||
                      (f == Family::Bjt && bjt_) || (f == Family::Varistor && varistor_) ||
                      (f == Family::Magnetic && magnetic_) || (f == Family::Analog && analog_) ||
                      (f == Family::Timing && timing_) || (f == Family::Connector && connector_);
        if (!loaded)
            throw InvalidOptions("browse: shard not loaded for family '" + category + "'");
    }
    switch (f) {
        case Family::Mosfet: return browse::browse_rows(mosfet_shard(), query);
        case Family::Diode: return browse::browse_rows(diode_shard(), query);
        case Family::Capacitor: return browse::browse_rows(capacitor_shard(), query);
        case Family::Resistor: return browse::browse_rows(resistor_shard(), query);
        case Family::Controller: return browse::browse_rows(controller_shard(), query);
        case Family::Igbt: return browse::browse_rows(igbt_shard(), query);
        case Family::Bjt: return browse::browse_rows(bjt_shard(), query);
        case Family::Varistor: return browse::browse_rows(varistor_shard(), query);
        case Family::Magnetic: return browse::browse_rows(magnetic_shard(), query);
        case Family::Analog: return browse::browse_rows(analog_shard(), query);
        case Family::Timing: return browse::browse_rows(timing_shard(), query);
        case Family::Connector: return browse::browse_rows(connector_shard(), query);
    }
    throw InvalidOptions("unknown family");
}

// The loaded shard of a family, handed to `fn` (the cross-reference curve helpers). As browse:
// with no data dir a shard can only come from load_shard_bytes.
template <class Fn>
auto Engine::with_shard(const std::string& family, Fn&& fn) {
    Family f = family_from_string(family);
    if (data_dir_.empty()) {
        bool loaded = (f == Family::Mosfet && mosfet_) || (f == Family::Diode && diode_) ||
                      (f == Family::Capacitor && capacitor_) ||
                      (f == Family::Resistor && resistor_) ||
                      (f == Family::Controller && controller_) || (f == Family::Igbt && igbt_) ||
                      (f == Family::Bjt && bjt_) || (f == Family::Varistor && varistor_) ||
                      (f == Family::Magnetic && magnetic_) || (f == Family::Analog && analog_) ||
                      (f == Family::Timing && timing_) || (f == Family::Connector && connector_);
        if (!loaded)
            throw InvalidOptions("cross-reference curves: shard not loaded for family '" +
                                 family + "'");
    }
    switch (f) {
        case Family::Mosfet: return fn(mosfet_shard());
        case Family::Diode: return fn(diode_shard());
        case Family::Capacitor: return fn(capacitor_shard());
        case Family::Resistor: return fn(resistor_shard());
        case Family::Controller: return fn(controller_shard());
        case Family::Igbt: return fn(igbt_shard());
        case Family::Bjt: return fn(bjt_shard());
        case Family::Varistor: return fn(varistor_shard());
        case Family::Magnetic: return fn(magnetic_shard());
        case Family::Analog: return fn(analog_shard());
        case Family::Timing: return fn(timing_shard());
        case Family::Connector: return fn(connector_shard());
    }
    throw InvalidOptions("unknown family");
}

void Engine::attach_candidate_curves(const std::string& family, json& candidates,
                                     const json& linenos) {
    with_shard(family, [&](const auto& shard) {
        browse::attach_candidate_curves(shard, candidates, linenos);
    });
}

json Engine::row_curves(const std::string& family, const json& lineno) {
    return with_shard(family,
                      [&](const auto& shard) { return browse::row_curves_json(shard, lineno); });
}

json Engine::fetch_record(const std::string& category, uint64_t offset, uint32_t length) {
    Family f = family_from_string(category);
    if (data_dir_.empty())
        throw DataError("", 0,
                        "fetch_record needs a data dir: this engine was built for the "
                        "preloaded-shard path, where the caller fetches the record itself "
                        "(HTTP Range over srcOffset/srcLength)");
    FileRecordFetcher fetcher(ndjson_path(f));
    return fetcher.fetch(offset, length);
}

std::vector<std::string> family_names() {
    std::vector<std::string> names;
    for (int i = static_cast<int>(Family::Mosfet); i <= static_cast<int>(Family::Connector); ++i)
        names.emplace_back(family_name(static_cast<Family>(i)));
    return names;
}

json family_fields(const std::string& category) {
    switch (family_from_string(category)) {
        case Family::Mosfet: return browse::field_names<MosfetRow>();
        case Family::Diode: return browse::field_names<DiodeRow>();
        case Family::Capacitor: return browse::field_names<CapacitorRow>();
        case Family::Resistor: return browse::field_names<ResistorRow>();
        case Family::Controller: return browse::field_names<ControllerRow>();
        case Family::Igbt: return browse::field_names<IgbtRow>();
        case Family::Bjt: return browse::field_names<BjtRow>();
        case Family::Varistor: return browse::field_names<VaristorRow>();
        case Family::Magnetic: return browse::field_names<MagneticRow>();
        case Family::Analog: return browse::field_names<AnalogRow>();
        case Family::Timing: return browse::field_names<TimingRow>();
        case Family::Connector: return browse::field_names<ConnectorRow>();
    }
    throw InvalidOptions("unknown family");
}

std::string select_string(const std::string& data_dir, const std::string& cache_dir,
                          const std::string& category, const std::string& req_json,
                          const std::string& options_json) {
    try {
        Engine eng(data_dir, cache_dir, /*quiet=*/true);
        json req = req_json.empty() ? json::object() : json::parse(req_json);
        json options = options_json.empty() ? json::object() : json::parse(options_json);
        return eng.select(category, req, options).dump();
    } catch (const NoCandidates& e) {
        json err;
        err["error"] = "NoCandidates";
        err["category"] = e.category;
        err["rejections"] = e.rejections;
        err["totalRowsConsidered"] = e.total_rows_considered;
        err["message"] = e.what();
        return err.dump();
    } catch (const std::exception& e) {
        return std::string("Exception: ") + e.what();
    }
}

namespace {
// dimensionWithTolerance-or-scalar -> scalar (nominal|minimum|maximum), matching kirchhoff_fill._scalar.
std::optional<double> dr_scalar(const json& o, const char* key) {
    if (!o.is_object() || !o.contains(key)) return std::nullopt;
    const json& v = o.at(key);
    if (v.is_number()) return v.get<double>();
    if (v.is_object()) {
        for (const char* k : {"nominal", "minimum", "maximum"})
            if (v.contains(k) && v.at(k).is_number()) return v.at(k).get<double>();
    }
    return std::nullopt;
}

bool is_numerical_aid(const std::string& name, const json& req) {
    if (name.rfind("Csn", 0) == 0 || name.rfind("Rsn", 0) == 0 || name.rfind("Csw", 0) == 0)
        return true;
    if (req.is_object() && req.value("name", std::string()) == "__kh_numerical_aid__") return true;
    return false;
}

bool has_num(const json& req, std::initializer_list<const char*> keys) {
    if (!req.is_object()) return false;
    for (const char* k : keys)
        if (!req.contains(k) || !req.at(k).is_number()) return false;
    return true;
}
}  // namespace

json select_components(Engine& engine, const json& tas, const json& options) {
    json out;
    out["components"] = json::array();
    const json empty = json::object();
    const json& inputs = tas.contains("inputs") ? tas.at("inputs") : empty;
    const json& dr = inputs.contains("designRequirements") ? inputs.at("designRequirements") : empty;
    auto vin = dr_scalar(dr, "inputVoltage");
    auto fsw = dr_scalar(dr, "switchingFrequency");
    std::optional<std::string> topology;
    if (options.is_object() && options.contains("topology") && options.at("topology").is_string())
        topology = options.at("topology").get<std::string>();
    // Forwarded to every select (ABT #3939). Checked here, before the walk: an error in the
    // call's own options is the caller's, so it throws instead of becoming a component's record.
    std::optional<size_t> max_candidates;
    if (options.is_object() && options.contains("maxCandidates")) {
        const json& m = options.at("maxCandidates");
        if (!m.is_number_integer() || m.get<int64_t>() < 1)
            throw InvalidOptions(InvalidReason::InvalidValue,
                                 "select_components: options.maxCandidates must be a positive "
                                 "integer, got " + m.dump());
        max_candidates = m.get<size_t>();
    }

    if (!tas.contains("topology") || !tas.at("topology").contains("stages"))
        throw InvalidOptions("select_components: TAS has no topology.stages[]");

    static const char* kFamilies[] = {"semiconductor", "magnetic", "capacitor", "resistor",
                                      "analog", "controller"};
    for (const auto& stage : tas.at("topology").at("stages")) {
        if (!stage.contains("circuit") || !stage.at("circuit").contains("components")) continue;
        for (const auto& comp : stage.at("circuit").at("components")) {
            if (!comp.contains("data") || !comp.at("data").is_object()) continue;
            const json& data = comp.at("data");
            std::string family;
            for (const char* f : kFamilies)
                if (data.contains(f)) { family = f; break; }
            if (family.empty()) continue;
            const json& req = data.contains("inputs") && data.at("inputs").contains("designRequirements")
                                  ? data.at("inputs").at("designRequirements")
                                  : empty;
            std::string name = comp.value("name", std::string());
            json rec;
            rec["ref"] = name;
            rec["family"] = family;
            if (stage.contains("name")) rec["stage"] = stage.at("name");

            // Already bound (real part present) -> leave untouched unless asked to reselect.
            const json& slot = data.at(family);
            bool already_bound = slot.is_object() && slot.contains("manufacturerInfo");
            if (family == "semiconductor") {
                // slot = {mosfet|diode: {...}}; bound if that inner object carries manufacturerInfo
                already_bound = false;
                if (slot.is_object())
                    for (auto it = slot.begin(); it != slot.end(); ++it)
                        if (it.value().is_object() && it.value().contains("manufacturerInfo"))
                            already_bound = true;
            }
            if (already_bound && !options.value("reselect", false)) {
                rec["filled"] = false;
                rec["deferred"] = "already bound";
                out["components"].push_back(rec);
                continue;
            }
            if (is_numerical_aid(name, req)) {
                rec["filled"] = false;
                rec["deferred"] = "numerical convergence aid (sim-only)";
                out["components"].push_back(rec);
                continue;
            }

            std::string category;
            json sel_options = json::object();
            if (max_candidates) sel_options["maxCandidates"] = *max_candidates;
            if (family == "magnetic") {
                // Rank-not-gate: the magnetic selector returns the closest catalogue matches even
                // when none fully meet the spec, so we no longer defer to MKF — we select here.
                category = "magnetic";
                // Best-effort operating-point currents (peak for saturation, rms for rating) when
                // the seed carries them; absent -> ranked by inductance closeness alone.
                if (auto p = dr_scalar(req, "peakCurrent")) sel_options["peakCurrent"] = *p;
                else if (auto mc = dr_scalar(req, "maximumCurrent")) sel_options["peakCurrent"] = *mc;
                if (auto r = dr_scalar(req, "rmsCurrent")) sel_options["rmsCurrent"] = *r;
            } else if (family == "semiconductor") {
                std::string kind = slot.is_object() && !slot.empty() ? slot.begin().key() : "";
                rec["kind"] = kind;
                if (kind == "mosfet") {
                    if (!has_num(req, {"ratedDrainSourceVoltage", "ratedContinuousDrainCurrent",
                                       "maximumOnResistance"})) {
                        rec["filled"] = false;
                        rec["deferred"] = "mosfet seed carries no rating requirement";
                        out["components"].push_back(rec);
                        continue;
                    }
                    category = "mosfet";
                    if (fsw) sel_options["opFsw"] = *fsw;
                } else if (kind == "diode") {
                    if (req.value("role", std::string()) == "bodyDiode" ||
                        !has_num(req, {"ratedReverseVoltage", "ratedForwardCurrent"})) {
                        rec["filled"] = false;
                        rec["deferred"] = "body diode / unswept rectifier seed";
                        out["components"].push_back(rec);
                        continue;
                    }
                    category = "diode";
                } else {
                    rec["filled"] = false;
                    rec["deferred"] = "unknown semiconductor kind";
                    out["components"].push_back(rec);
                    continue;
                }
            } else if (family == "capacitor") {
                category = "capacitor";
            } else if (family == "resistor") {
                category = "resistor";
            } else if (family == "controller") {
                if (!topology || !vin || !fsw) {
                    rec["filled"] = false;
                    rec["deferred"] = "controller: need topology + Vin + fsw";
                    out["components"].push_back(rec);
                    continue;
                }
                category = "controller";
                sel_options["topology"] = *topology;
                sel_options["inputVoltage"] = *vin;
                sel_options["switchingFrequency"] = *fsw;
            } else {
                rec["filled"] = false;
                rec["deferred"] = "no filler for " + family;
                out["components"].push_back(rec);
                continue;
            }

            try {
                json sel = engine.select(category, req, sel_options);
                rec["category"] = category;
                rec["filled"] = true;
                rec["selection"] = sel;
                if (!sel.at("candidates").empty())
                    rec["mpn"] = sel.at("candidates")[0].at("mpn");
                out["components"].push_back(rec);
            } catch (const NoCandidates& e) {
                rec["filled"] = false;
                rec["category"] = category;
                rec["error"] = "NoCandidates";
                rec["rejections"] = e.rejections;
                rec["totalRowsConsidered"] = e.total_rows_considered;
                out["components"].push_back(rec);
            } catch (const InvalidOptions& e) {
                // This seed's requirement cannot be read (ABT #3939): its record says why, and
                // the other components are still selected.
                rec["filled"] = false;
                rec["category"] = category;
                rec["error"] = "InvalidOptions";
                rec["reason"] = to_string(e.reason);
                rec["message"] = e.what();
                out["components"].push_back(rec);
            }
        }
    }
    return out;
}

json bind_part(const json& tas, const std::string& ref, const json& envelope) {
    if (!envelope.is_object() || envelope.empty())
        throw InvalidOptions("bind_part: envelope is not a non-empty object");
    std::string fam = envelope.begin().key();  // family slot key (semiconductor|capacitor|...)
    json t = tas;
    if (!t.contains("topology") || !t.at("topology").contains("stages"))
        throw InvalidOptions("bind_part: TAS has no topology.stages[]");
    for (auto& stage : t.at("topology").at("stages")) {
        if (!stage.contains("circuit") || !stage.at("circuit").contains("components")) continue;
        for (auto& comp : stage.at("circuit").at("components")) {
            if (comp.value("name", std::string()) != ref) continue;
            if (!comp.contains("data") || !comp.at("data").is_object())
                comp["data"] = json::object();
            comp["data"][fam] = envelope.at(fam);  // verbatim, already schema-valid
            return t;
        }
    }
    throw InvalidOptions("bind_part: no component named '" + ref + "'");
}

ShardMeta build_and_write_index(const std::string& data_dir, const std::string& out_dir,
                                const std::string& family) {
    Engine eng(data_dir, out_dir, /*quiet=*/false);
    eng.seed_index_from_published(family);
    ShardMeta m = eng.build_index(family);
    // Publish under the name the manifest and the SPA use. build_index() went
    // through the Engine's CACHE path, which is data-dir-keyed since v12.
    eng.publish_index(family);
    return m;
}

}  // namespace api
}  // namespace kelvin
