#pragma once
#include "scheduler.hpp"
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <stdexcept>
#include <vector>
struct sqlite3;
struct sqlite3_stmt;
namespace td {
namespace fs = std::filesystem;
inline constexpr uint32_t max_block_bytes=1024*1024;
std::string sha256(std::string_view data);
std::string sha256_file(const fs::path& path,const std::function<bool()>& cancelled={});

// Reusable SHA-256 state for a sequential stream. This lets a single-range
// transfer hash bytes while they are already in the write buffer instead of
// reading the completed file back from storage.
class Sha256State {
public:
    Sha256State();
    ~Sha256State();
    Sha256State(const Sha256State&)=delete;
    Sha256State& operator=(const Sha256State&)=delete;
    void update(const void* data,size_t size);
    std::string finish();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
std::string block_digest(std::string_view data);
uint64_t block_digest_u64(std::string_view data) noexcept;
void format_hex64(uint64_t value,char out[16]) noexcept;
std::string utf8(const fs::path& path);
fs::path native_path(const fs::path& path);
fs::path canonical_target(const fs::path& path);
std::string logical_path(const fs::path& path);
uint64_t target_size(const fs::path& path);
uint64_t available_disk_space(const fs::path& path);
class FileLock {
public:
    explicit FileLock(const fs::path& path);
    ~FileLock();
    FileLock(const FileLock&)=delete;
    FileLock& operator=(const FileLock&)=delete;
private:
    intptr_t handle_=-1;
};
struct Saved {
    std::string target;
    std::string etag;
    std::string expected;
    std::string source_origin;
    uint64_t durable=0;
    int64_t total=-1;
};
struct BlockDigest {uint64_t offset;uint32_t length;uint64_t xxh64;};
struct IntegrityError:std::runtime_error {using std::runtime_error::runtime_error;};
class Journal {
public:
    explicit Journal(const fs::path& path);
    ~Journal();
    std::optional<Saved> load(const std::string& key);
    void save(const std::string& key,const Saved& record,const std::vector<BlockDigest>& blocks={},
              const std::vector<uint64_t>& discard={});
    // Low-overhead crash-safe sidecar append for mid-transfer checkpoints:
    // writes packed 24-byte block digests + xxHash64 frame checksum directly to
    // the OS page cache without SQLite B-tree splits or ext4 fdatasync barriers.
    // On SIGKILL recovery, load() automatically folds any valid frames into SQLite.
    void append_fast(const std::string& key,const Saved& record,const std::vector<BlockDigest>& blocks);
    void remove_sidecar(const std::string& key) noexcept;
    std::optional<Coverage> verified_coverage(const std::string& key,const fs::path& path,
        uint64_t durable,int64_t total,const std::function<bool()>& cancelled,
        std::vector<uint64_t>* damaged=nullptr);
    void erase(const std::string& key);
    void reset_task(const std::string& key,const std::string& target,const std::string& expected,int64_t total);
    void compact_wal() noexcept;
private:
    fs::path sidecar_path(const std::string& key) const;
    void fold_sidecar_if_present(const std::string& key);
    fs::path dir_;
    sqlite3* db_=nullptr;
    uint32_t writes_since_compact_=0;
    sqlite3_stmt* load_stmt_=nullptr;
    sqlite3_stmt* upsert_task_stmt_=nullptr;
    sqlite3_stmt* delete_block_stmt_=nullptr;
    sqlite3_stmt* upsert_block_stmt_=nullptr;
    sqlite3_stmt* erase_blocks_stmt_=nullptr;
    sqlite3_stmt* erase_task_stmt_=nullptr;
    sqlite3_stmt* select_blocks_stmt_=nullptr;
};
FILE* open_target(const fs::path& path,bool existing);
intptr_t native_file_handle(FILE* file) noexcept;
void seek_target(FILE* file,uint64_t offset);
// The download worker uses position-based writes on its dedicated stream.
void write_target_at(FILE* file,uint64_t offset,const char* data,size_t length);
void read_target_at(FILE* file,uint64_t offset,char* data,size_t length);
void write_target_handle_at(intptr_t handle,uint64_t offset,const char* data,size_t length);
void preallocate_target(FILE* file,uint64_t size) noexcept;
void sync_target(FILE* file);
}
