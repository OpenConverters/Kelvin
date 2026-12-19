// The verification receipt (<shard>.verified, KelvinApi.cpp load_or_build): once a cached shard
// passes the full streamed check against its source NDJSON, later loads skip re-reading the whole
// source while the source and shard files are exactly the ones checked (device, inode, size,
// modification time). The public server re-read 3.6-4.2 GB per family open without it
// (2026-12-18). These tests drive a real Engine over the bjts.ndjson fixture in a scratch dir.
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "KelvinApi.hpp"

namespace fs = std::filesystem;
using kelvin::api::Engine;

namespace {

struct Scratch {
    fs::path root, data, cache;
    explicit Scratch(const std::string& tag) {
        root = fs::path(KELVIN_TEST_DIR) / ("_verify_receipt_" + tag);
        fs::remove_all(root);
        data = root / "data";
        cache = root / "cache";
        fs::create_directories(data);
        fs::create_directories(cache);
        fs::copy_file(fs::path(KELVIN_TEST_DIR) / "fixtures" / "bjts.ndjson", source());
    }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    fs::path source() const { return data / "bjts.ndjson"; }
    fs::path shard() const {
        for (const auto& e : fs::directory_iterator(cache)) {
            const std::string n = e.path().filename().string();
            if (n.rfind("bjt-", 0) == 0 && e.path().extension() == ".kidx") return e.path();
        }
        return {};
    }
    fs::path receipt() const { return fs::path(shard().string() + ".verified"); }
    void load() const { Engine(data.string(), cache.string(), true).browse("bjt", {{"limit", 1}}); }
};

fs::file_time_type mtime(const fs::path& p) { return fs::last_write_time(p); }

// Mtime granularity on some filesystems is coarse; make sure a rewrite gets a new stamp.
void tick() { std::this_thread::sleep_for(std::chrono::milliseconds(20)); }

// Swap one byte of the source for another, in place: same inode, same size, different content.
void edit_in_place(const fs::path& p) {
    std::fstream f(p, std::ios::in | std::ios::out | std::ios::binary);
    f.seekg(0);
    char c = 0;
    f.get(c);
    REQUIRE(c == '{');
    std::string line;
    std::getline(f, line);
    const auto pos = line.find("\"name\"");
    REQUIRE(pos != std::string::npos);
    f.seekp(1 + static_cast<std::streamoff>(pos) + 1);   // the 'n' of "name"
    f.put('N');
}

}  // namespace

TEST_CASE("a verified shard leaves a receipt and the next load reads neither file again",
          "[index][receipt]") {
    Scratch s("a");
    s.load();
    REQUIRE(fs::exists(s.shard()));
    REQUIRE(fs::exists(s.receipt()));
    std::ifstream in(s.receipt());
    std::string tag;
    in >> tag;
    CHECK(tag == "kelvin-verified-v1");

    const auto shard_t = mtime(s.shard());
    const auto receipt_t = mtime(s.receipt());
    tick();
    s.load();
    CHECK(mtime(s.shard()) == shard_t);       // not rebuilt
    CHECK(mtime(s.receipt()) == receipt_t);   // the receipt matched: no full check, no rewrite
}

TEST_CASE("the receipt is trusted only for the exact files: a touched source is re-verified",
          "[index][receipt]") {
    Scratch s("b");
    s.load();
    const auto shard_t = mtime(s.shard());
    const auto receipt_t = mtime(s.receipt());
    tick();
    fs::last_write_time(s.source(), fs::file_time_type::clock::now());   // same bytes, new mtime
    s.load();
    CHECK(mtime(s.shard()) == shard_t);       // content unchanged: the full check passes
    CHECK(mtime(s.receipt()) != receipt_t);   // ...and records the new stamp
}

TEST_CASE("a replaced source file (a deploy's move) is re-verified", "[index][receipt]") {
    Scratch s("c");
    s.load();
    const auto receipt_t = mtime(s.receipt());
    tick();
    const fs::path tmp = s.data / "bjts.ndjson.new";
    fs::copy_file(s.source(), tmp);
    fs::rename(tmp, s.source());   // same bytes, new inode
    s.load();
    CHECK(mtime(s.receipt()) != receipt_t);
}

TEST_CASE("an edited source is still caught and the shard rebuilt", "[index][receipt]") {
    Scratch s("d");
    s.load();
    const auto shard_t = mtime(s.shard());
    tick();
    edit_in_place(s.source());   // same size, new content, new mtime
    s.load();
    CHECK(mtime(s.shard()) != shard_t);
}

TEST_CASE("without a receipt the full check runs: a same-size edit with its mtime restored is "
          "caught only by the full check", "[index][receipt]") {
    Scratch s("e");
    s.load();
    const auto shard_t = mtime(s.shard());
    const auto src_t = mtime(s.source());
    tick();
    edit_in_place(s.source());
    fs::last_write_time(s.source(), src_t);   // deliberate tampering: the stamp looks unchanged

    // With the receipt, the stamps match and the shard is kept (the documented trade-off).
    s.load();
    CHECK(mtime(s.shard()) == shard_t);

    // Remove the receipt and the full streamed check sees the content change.
    fs::remove(s.receipt());
    s.load();
    CHECK(mtime(s.shard()) != shard_t);
}
