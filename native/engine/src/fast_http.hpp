#pragma once
#include "adaptive.hpp"
#include "resources.hpp"
#include "scheduler.hpp"
#include "storage.hpp"
#include <turbodl/engine.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace td {

struct FastHttpConfig {
    std::string url;
    std::string target_path;
    std::string key;
    std::string expected_sha256;
    std::string representation_id;
    std::string source_origin;
    std::string source_identity;
    std::string budget_key;
    std::vector<std::pair<std::string, std::string>> headers;

    // Initial state imported from Task (supports resume & mid-transfer handoff)
    std::string etag;
    std::string validator_origin;
    Coverage initial_coverage;
    int64_t total = -1;
    int64_t expected_length = -1;
    uint64_t source_offset = 0;
    int64_t source_length = -1;
    uint64_t maximum_bytes = 0;
    uint64_t window = 32ULL * 1024 * 1024;
    uint32_t connections = 1;
    uint32_t host_limit = 512;
    uint32_t retry_count = 3;
    uint32_t connect_ms = 10000;
    uint32_t read_ms = 30000;
    uint64_t buffer_budget = 16ULL * 1024 * 1024;
    bool loopback = false;
    bool whole_file = false;
    bool internal = false;
    bool identity_checked = false;
    bool range_supported = false;
    bool session_range_allowed = false;
    bool disk_space_checked = false;
    bool preallocated = false;
    bool skip_final_hash = false;
    bool auto_concurrency = false;
    bool slow_start = false;
    bool dynamic_split = true;
    bool tail_assist = true;
    std::string version_string = "0.8.2-beta.2";

    FILE* file = nullptr;
    Journal* journal = nullptr;
    std::atomic<uint32_t>* command = nullptr;
    std::atomic<bool>* engine_stopping = nullptr;
    std::atomic<uint64_t>* task_speed_limit = nullptr;
    std::atomic<uint64_t>* network_epoch = nullptr;
    uint64_t initial_network_epoch = 0;
    std::chrono::steady_clock::time_point submitted_at{};
    std::function<void()> wake_reactor;
};

struct FastHttpProgress {
    uint64_t downloaded_bytes = 0;
    uint64_t durable_bytes = 0;
    uint64_t wire_bytes = 0;
    int64_t total_bytes = -1;
    uint64_t request_count = 0;
    uint32_t active_requests = 0;
    uint32_t peak_active_requests = 0;
    uint32_t http_status = 0;
    uint64_t finished_requests = 0;
    uint64_t new_connections = 0;
    uint64_t dns_us_sum = 0;
    uint64_t connect_us_sum = 0;
    uint64_t first_byte_us_sum = 0;
    uint64_t task_first_byte_us = 0;
    uint32_t active_connections = 0;
    uint32_t peak_connections = 0;
    uint64_t tail_handoffs = 0;
    uint64_t range_bytes = 0;
    uint32_t concurrency_target = 0;
    uint32_t identity = TD_UNVERIFIED;
    bool transfer_started = false;
};

enum class FastHttpOutcome : uint8_t {
    RUNNING = 0,
    COMPLETED = 1,
    PAUSED_OR_CANCELLED = 2,
    FAILED = 3,
    FALLBACK_TO_CURL = 4,
};

struct FastHttpResult {
    FastHttpOutcome outcome = FastHttpOutcome::RUNNING;
    uint32_t error_code = TD_ERROR_NONE;
    std::string error_message;
    uint32_t fallback_http_status = 0;
    uint64_t fallback_retry_ms = 0;
    Coverage coverage;
    std::vector<BlockDigest> pending_blocks;
    std::string etag;
    std::string validator_origin;
    int64_t total = -1;
    bool whole_file = false;
    bool identity_checked = false;
    bool range_supported = false;
    bool session_range_allowed = false;
    bool disk_space_checked = false;
    bool preallocated = false;
    uint64_t durable_bytes = 0;
    std::string stream_sha256;
    bool stream_sha256_valid = false;
    FastHttpProgress progress;
};

class FastHttpSession {
public:
    explicit FastHttpSession(FastHttpConfig config);
    ~FastHttpSession();
    FastHttpSession(const FastHttpSession&) = delete;
    FastHttpSession& operator=(const FastHttpSession&) = delete;

    void wake() noexcept;
    bool finished() const noexcept;
    FastHttpProgress poll_progress() const;
    // Joins workers and extracts final state once finished() or on stop/pause.
    FastHttpResult finish_and_collect();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace td
