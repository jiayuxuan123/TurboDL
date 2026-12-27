#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "fast_http.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/epoll.h>
#include <sys/eventfd.h>
#endif
#endif

namespace td {
namespace {
using Clock = std::chrono::steady_clock;
constexpr uint64_t kMaxOffset = static_cast<uint64_t>(INT64_MAX);
constexpr size_t kMaxHeaderBytes = 65536;
constexpr size_t kMinDirectFlush = 65536;

#ifdef _WIN32
using SockFd = SOCKET;
constexpr SockFd kInvalidSock = INVALID_SOCKET;
inline void close_sock(SockFd s) noexcept {
    if (s != kInvalidSock) ::closesocket(s);
}
inline bool sock_would_block() noexcept {
    const int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEINTR;
}
inline bool sock_in_progress() noexcept {
    const int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}
inline bool set_nonblocking(SockFd s) noexcept {
    u_long mode = 1;
    return ::ioctlsocket(s, FIONBIO, &mode) == 0;
}
#else
using SockFd = int;
constexpr SockFd kInvalidSock = -1;
inline void close_sock(SockFd s) noexcept {
    if (s != kInvalidSock) ::close(s);
}
inline bool sock_would_block() noexcept {
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}
inline bool sock_in_progress() noexcept {
    return errno == EINPROGRESS || errno == EWOULDBLOCK || errno == EAGAIN;
}
inline bool set_nonblocking(SockFd s) noexcept {
    const int flags = ::fcntl(s, F_GETFL, 0);
    return flags >= 0 && ::fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}
#endif

std::string lower_copy(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string trim_copy(std::string_view s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return std::string(s.substr(a, b - a));
}

bool parse_u64(std::string_view s, uint64_t& out) {
    if (s.empty()) return false;
    auto [p, e] = std::from_chars(s.data(), s.data() + s.size(), out);
    return e == std::errc{} && p == s.data() + s.size() && out <= kMaxOffset;
}

bool public_v4(uint32_t ip) noexcept {
    return (ip >> 24) != 0 && (ip >> 24) != 10 && (ip >> 24) != 127 &&
           (ip >> 16) != 0xa9fe && (ip >> 20) != 0xac1 && (ip >> 16) != 0xc0a8 &&
           (ip >> 22) != 0x191 && (ip >> 28) < 14;
}

bool public_v6(const unsigned char* b, bool test_loopback) noexcept {
    bool zero = true;
    for (int i = 0; i < 15; ++i) if (b[i] != 0) { zero = false; break; }
    if (zero) return test_loopback && b[15] == 1;
    bool v4mapped = true;
    for (int i = 0; i < 10; ++i) if (b[i] != 0) { v4mapped = false; break; }
    if (v4mapped && b[10] == 255 && b[11] == 255) {
        uint32_t v = (uint32_t(b[12]) << 24) | (uint32_t(b[13]) << 16) | (uint32_t(b[14]) << 8) | b[15];
        return public_v4(v) || (test_loopback && (v >> 24) == 127);
    }
    return (b[0] & 0xe0) == 0x20 && !(b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0d && b[3] == 0xb8);
}

bool sockaddr_allowed(const sockaddr* sa, bool test_loopback) noexcept {
    if (!sa) return false;
    if (sa->sa_family == AF_INET) {
        const auto ip = ntohl(reinterpret_cast<const sockaddr_in*>(sa)->sin_addr.s_addr);
        return public_v4(ip) || (test_loopback && (ip >> 24) == 127);
    }
    if (sa->sa_family == AF_INET6) {
        return public_v6(reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr.s6_addr, test_loopback);
    }
    return false;
}

struct ParsedUrl {
    std::string host;
    std::string port_str;
    std::string host_header;
    std::string target;
};

bool parse_plain_http_url(std::string_view url, ParsedUrl& out) {
    if (url.size() <= 7) return false;
    if (lower_copy(url.substr(0, 7)) != "http://") return false;
    std::string_view rest = url.substr(7);
    if (auto frag = rest.find('#'); frag != std::string_view::npos) rest = rest.substr(0, frag);
    size_t slash = rest.find('/');
    size_t qmark = rest.find('?');
    size_t auth_end = std::min(slash, qmark);
    std::string_view auth = (auth_end == std::string_view::npos) ? rest : rest.substr(0, auth_end);
    if (auth.empty() || auth.find('@') != std::string_view::npos) return false;

    std::string_view host;
    std::string_view port = "80";
    if (auth.front() == '[') {
        auto close = auth.find(']');
        if (close == std::string_view::npos || close <= 1) return false;
        host = auth.substr(1, close - 1);
        if (close + 1 < auth.size()) {
            if (auth[close + 1] != ':') return false;
            port = auth.substr(close + 2);
            if (port.empty()) return false;
        }
        out.host_header = "[" + std::string(host) + "]";
        if (port != "80") { out.host_header += ":"; out.host_header += port; }
    } else {
        auto colon = auth.rfind(':');
        if (colon != std::string_view::npos) {
            host = auth.substr(0, colon);
            port = auth.substr(colon + 1);
            if (port.empty()) return false;
        } else {
            host = auth;
        }
        out.host_header = std::string(host);
        if (port != "80") { out.host_header += ":"; out.host_header += port; }
    }
    uint64_t port_num = 0;
    if (host.empty() || !parse_u64(port, port_num) || port_num == 0 || port_num > 65535) return false;
    out.host = std::string(host);
    out.port_str = std::string(port);
    if (auth_end == std::string_view::npos) {
        out.target = "/";
    } else if (rest[auth_end] == '?') {
        out.target = "/" + std::string(rest.substr(auth_end));
    } else {
        out.target = std::string(rest.substr(auth_end));
    }
    for (unsigned char c : out.target) {
        if (c <= 0x20 || c == 0x7f) return false;
    }
    return true;
}

struct ResolvedAddr {
    sockaddr_storage storage{};
    socklen_t length = 0;
    int family = 0;
    int socktype = SOCK_STREAM;
    int protocol = IPPROTO_TCP;
};

struct RangeRetry {
    uint32_t attempts = 0;
    uint64_t end = 0;
    Clock::time_point ready_at{};
};

void configure_socket(SockFd s, uint32_t total_slots) noexcept {
    int one = 1;
    (void)::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
    (void)::setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&one), sizeof(one));
#ifdef SO_NOSIGPIPE
    (void)::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<const char*>(&one), sizeof(one));
#endif
#ifdef _WIN32
    if (total_slots <= 16) {
        int rcvbuf = total_slots <= 4 ? (1024 * 1024) : (512 * 1024);
        (void)::setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf), sizeof(rcvbuf));
    }
#elif defined(__linux__)
    if (total_slots >= 64) {
        int rcvbuf = total_slots >= 128 ? (128 * 1024) : (256 * 1024);
        (void)::setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf), sizeof(rcvbuf));
    }
#else
    (void)total_slots;
#endif
}

struct ActiveRecord {
    std::mutex boundary;
    uint64_t id = 0;
    uint64_t begin = 0;
    std::atomic<uint64_t> cursor{0};
    std::atomic<uint64_t> end{0};
    std::atomic<bool> tail_cut{false};
    std::atomic<bool> headers_ready{false};
    std::atomic<uint64_t> body_bytes{0};
    std::atomic<double> bps{0.0};
    Clock::time_point started_at{};
    // Other shards sample these times while the owner is receiving the body.
    std::atomic<Clock::time_point> first_byte_at{}, last_body_at{};
    Clock::time_point last_tail_split_at{};
    uint8_t tail_splits = 0;
};

struct Conn {
    enum class State : uint8_t { CONNECTING, SENDING, HEADERS, BODY };
    SockFd fd = kInvalidSock;
    State state = State::CONNECTING;
    uint64_t lease_id = 0;
    std::shared_ptr<ActiveRecord> active;

    Range assigned{};
    uint64_t cursor = 0;
    uint64_t body_bytes = 0;
    uint64_t expected_body_len = 0;
    bool has_content_length = false;
    bool keep_alive = true;
    bool reused_conn = false;
    bool forbid_reuse = false;
    bool open_ended = false;
    bool fresh_connect = false;
    bool registered = false;
    uint32_t current_events = 0;
    size_t shard_slot = 0;

    std::string req_buf;
    size_t req_sent = 0;
    std::string hdr_buf;
    std::vector<char> carry;
    std::unique_ptr<char[]> partial_slab;
    size_t partial_size = 0;
    size_t buffered() const noexcept { return partial_size + carry.size(); }

    long status = 0;
    std::string etag;
    std::string content_range;

    Clock::time_point started_at{};
    Clock::time_point connect_done_at{};
    Clock::time_point first_byte_at{};
    Clock::time_point last_io_at{};
    Clock::time_point sample_at{};
    Clock::time_point carry_started_at{};
    Clock::time_point throttled_until{};
    uint64_t sampled_bytes = 0;
    double bps = 0.0;
};

struct WriteJob {
    std::unique_ptr<char[]> slab;
    uint64_t offset = 0;
    uint32_t length = 0;
};

} // namespace

struct FastHttpSession::Impl {
    FastHttpConfig cfg;
    ParsedUrl parsed{};
    intptr_t file_handle = -1;
    uint32_t max_shards = 1;
    std::atomic<uint32_t> active_shard_count{1};
    std::mutex shard_spawn_mu;
    uint64_t pool_lease_id = 0;
    size_t min_direct_flush = kMinDirectFlush;
    size_t block_cap = 256 * 1024;
    size_t max_slabs = 16;
    bool use_stream_hash = false;
    bool retain_partial = false;

    // Fixed-memory zero-copy slab pool + dedicated single ordered writer thread:
    // - Network shards recv() directly into a pooled slab and hand it off in O(1)
    //   without blocking on disk WriteFile/pwrite.
    // - Single writer thread eliminates NTFS FILE_OBJECT->Lock & Linux ext4
    //   inode->i_rwsem multi-thread contention while capping total payload RAM
    //   at O(1) (4-8 MiB even at c=256/512!).
    std::mutex io_mu;
    std::condition_variable io_write_cv;
    std::condition_variable io_slab_cv;
    std::vector<std::unique_ptr<char[]>> free_slabs;
    size_t allocated_slabs = 0;
    uint32_t slab_waiters = 0;
    std::deque<WriteJob> write_queue;
    bool writer_stopping = false;
    std::atomic<uint64_t> pending_write_jobs{0};
    std::thread writer_thread;

    // Instant wakeup CV for idle network shards (monotonically versioned -> 0% idle spin!)
    std::mutex shard_cv_mu;
    std::condition_variable shard_cv;
    std::atomic<uint64_t> work_epoch{0};

    // Shared warm HTTP/1.1 keep-alive socket pool across all shards (zero wasted handshakes!)
    std::mutex ka_mu;
    std::deque<SockFd> shared_keepalive;

    std::mutex mu;
    std::vector<ResolvedAddr> addrs;
    bool dns_done = false;
    uint64_t dns_epoch = 0;
    uint64_t dns_us = 0;
    size_t next_addr = 0;

    Coverage coverage;
    Coverage inflight_writes;
    // Union of completed, queued and assigned bytes. A normal write or
    // completion changes ownership only. Rebuild on holes and retry deadlines.
    Coverage occupied;
    bool rebuild_occupied = true;
    std::vector<BlockDigest> uncommitted_blocks;
    std::map<uint64_t, RangeRetry> range_retries;
    std::set<uint64_t> fresh_connect_offsets;
    std::vector<std::shared_ptr<ActiveRecord>> active_records;
    uint32_t throughput_recycles = 0;
    uint32_t rejected_ranges = 0;
    Clock::time_point next_silent_batch{};
    unsigned silent_probes = 0;
    uint64_t next_active_id = 1;

    std::string etag;
    std::string validator_origin;
    int64_t total = -1;
    bool caller_known_size = false;
    bool whole_file = false;
    bool identity_checked = false;
    std::atomic<bool> range_supported{false};
    bool session_range_allowed = false;
    bool disk_space_checked = false;
    bool preallocated = false;
    bool probe_in_flight = false;

    SourceEstimate source_speed{};
#ifdef _WIN32
    bool short_startup = false;
#endif
    AdaptiveSlots adaptive{};
    uint32_t adaptive_cached_ceiling = 0;
    Clock::time_point next_adaptive_check{};
    Clock::time_point next_tail_check{};
    Clock::time_point last_tdj_flush{};
    Clock::time_point last_reactor_wake{};
    uint64_t tdj_flushed_bytes = 0;
    uint64_t last_range_bytes = 0;
    uint32_t last_concurrency_target = 0;
    uint64_t tail_handoffs = 0;

    // Stream SHA-256 (only used on single writer thread when connections==1)
    std::unique_ptr<Sha256State> stream_hash;
    uint64_t stream_hash_offset = 0;
    bool stream_hash_valid = false;

    std::mutex speed_mu;
    double task_tokens = 0.0;
    Clock::time_point task_token_time = Clock::now();

    std::atomic<uint64_t> downloaded_bytes{0};
    std::atomic<uint64_t> durable_bytes{0};
    std::atomic<uint64_t> wire_bytes{0};
    std::atomic<int64_t> total_bytes{-1};
    std::atomic<uint64_t> request_count{0};
    std::atomic<uint32_t> active_requests{0};
    std::atomic<uint32_t> peak_active_requests{0};
    std::atomic<uint32_t> http_status{0};
    std::atomic<uint64_t> finished_requests{0};
    std::atomic<uint64_t> new_connections{0};
    std::atomic<uint64_t> dns_us_sum{0};
    std::atomic<uint64_t> connect_us_sum{0};
    std::atomic<uint64_t> first_byte_us_sum{0};
    std::atomic<uint64_t> task_first_byte_us{0};
    std::atomic<uint32_t> active_connections{0};
    std::atomic<uint32_t> peak_connections{0};
    std::atomic<bool> transfer_started{false};

    std::atomic<uint8_t> outcome{static_cast<uint8_t>(FastHttpOutcome::RUNNING)};
    std::atomic<bool> stop_workers{false};
    std::atomic<uint32_t> alive_workers{0};
    uint32_t error_code = TD_ERROR_NONE;
    std::string error_message;
    uint32_t fallback_http_status = 0;
    uint64_t fallback_retry_ms = 0;

    struct ShardWake {
#ifdef __linux__
        int efd = -1;
#elif !defined(_WIN32)
        int pipe_r = -1;
        int pipe_w = -1;
#endif
        void init() {
#ifdef __linux__
            efd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
#elif !defined(_WIN32)
            int p[2]{-1, -1};
            if (::pipe(p) == 0) {
                (void)set_nonblocking(p[0]);
                (void)set_nonblocking(p[1]);
                pipe_r = p[0]; pipe_w = p[1];
            }
#endif
        }
        void signal() noexcept {
#ifdef __linux__
            if (efd >= 0) { uint64_t v = 1; auto r = ::write(efd, &v, sizeof(v)); (void)r; }
#elif !defined(_WIN32)
            if (pipe_w >= 0) { char b = 1; auto r = ::write(pipe_w, &b, 1); (void)r; }
#endif
        }
        void drain() noexcept {
#ifdef __linux__
            if (efd >= 0) { uint64_t v = 0; while (::read(efd, &v, sizeof(v)) > 0) {} }
#elif !defined(_WIN32)
            if (pipe_r >= 0) { char b[64]; while (::read(pipe_r, b, sizeof(b)) > 0) {} }
#endif
        }
        ~ShardWake() {
#ifdef __linux__
            if (efd >= 0) ::close(efd);
#elif !defined(_WIN32)
            if (pipe_r >= 0) ::close(pipe_r);
            if (pipe_w >= 0) ::close(pipe_w);
#endif
        }
    };

    std::vector<std::unique_ptr<ShardWake>> wakes;
    std::vector<std::thread> workers;

    explicit Impl(FastHttpConfig c) : cfg(std::move(c)) {
        file_handle = native_file_handle(cfg.file);
        coverage = cfg.initial_coverage;
        etag = cfg.etag;
        validator_origin = cfg.validator_origin;
        total = cfg.total;
        caller_known_size = cfg.total >= 0;
        whole_file = cfg.whole_file;
        identity_checked = cfg.identity_checked;
        range_supported = cfg.range_supported;
        session_range_allowed = cfg.session_range_allowed;
        disk_space_checked = cfg.disk_space_checked;
        preallocated = cfg.preallocated;
        downloaded_bytes.store(coverage.bytes(), std::memory_order_relaxed);
        durable_bytes.store(coverage.bytes(), std::memory_order_relaxed);
        tdj_flushed_bytes = coverage.bytes();
        total_bytes.store(total, std::memory_order_relaxed);
        last_tdj_flush = Clock::now();
        last_reactor_wake = Clock::now();
        dns_epoch = cfg.initial_network_epoch;

        if (!parse_plain_http_url(cfg.url, parsed) || file_handle < 0) {
            set_terminal(FastHttpOutcome::FALLBACK_TO_CURL, TD_ERROR_NONE, "");
            return;
        }

        const uint32_t eff_conns = std::min(cfg.connections, cfg.host_limit);
        // Reserve at most one receive slab per peer only when there are
        // always spare slabs for the writer, header bytes and retries.
        retain_partial = eff_conns <= 4;
        if (eff_conns <= 1) {
            max_shards = 1;
            block_cap = 512 * 1024;
            max_slabs = 6; // 3 MiB L3-resident zero-copy ring
        } else if (eff_conns <= 8) {
            max_shards = 1;
            block_cap = 512 * 1024;
            max_slabs = 10; // 5 MiB total: keeps 512 KiB low-syscall writes + headroom > 8
        } else if (eff_conns <= 16) {
            max_shards = 1;
            block_cap = 256 * 1024;
            max_slabs = 16; // 4 MiB total
        } else if (eff_conns <= 63) {
            max_shards = 2;
            block_cap = 256 * 1024;
            max_slabs = 16; // 4 MiB total
        } else {
            const uint32_t hw = std::max<uint32_t>(2u, std::thread::hardware_concurrency());
            const uint32_t desired = hw >= 8 ? 4u : 2u;
            max_shards = std::min(eff_conns, desired);
            block_cap = 256 * 1024;
            max_slabs = 16; // 4 MiB hard cap even at c=256/512!
        }

        // Real two-part memory accounting:
        // When the engine buffer budget can hold our O(1) shared slab pool plus headroom
        // (>= slab_pool + 512 KiB), reserve the exact slab pool once and bill each active
        // connection its true worst-case user-space footprint (24 KiB with carry capped at
        // 16 KiB at high concurrency). Tiny explicit budgets (e.g., 80 KiB unit tests)
        // stay on legacy 80 KiB/conn billing to preserve strict single-connection contracts.
        const uint64_t slab_pool_bytes = static_cast<uint64_t>(max_slabs) * static_cast<uint64_t>(block_cap);
        if (cfg.buffer_budget >= slab_pool_bytes + 512ULL * 1024) {
            pool_lease_id = process_resources().acquire_pool(slab_pool_bytes);
        }
        min_direct_flush = (pool_lease_id != 0 && eff_conns >= 32) ? (16 * 1024) : kMinDirectFlush;

        if (cfg.connections == 1 && cfg.source_offset == 0 && coverage.bytes() == 0 &&
            (!cfg.skip_final_hash || !cfg.expected_sha256.empty())) {
            stream_hash = std::make_unique<Sha256State>();
            stream_hash_offset = 0;
            stream_hash_valid = true;
            use_stream_hash = true;
        }

        writer_thread = std::thread([this] { run_writer(); });

        wakes.reserve(max_shards);
        for (uint32_t i = 0; i < max_shards; ++i) {
            auto w = std::make_unique<ShardWake>();
            w->init();
            wakes.push_back(std::move(w));
        }

        // Lazy shard spawning: always start with shard 0 only. Extra shards (2 or 4)
        // spawn on demand only once total > 64 MiB and active ceiling >= 32/64, so
        // small files (<= 64 MiB) and low-connection adaptive runs pay zero extra threads.
        active_shard_count.store(1, std::memory_order_release);
        alive_workers.store(1, std::memory_order_release);
        workers.reserve(max_shards);
        workers.emplace_back([this] { run_shard(0); });
    }

    ~Impl() {
        stop_and_join();
    }

    void ensure_shards_for(uint32_t target_ceiling) noexcept {
        if (max_shards <= 1 || should_stop()) return;
        uint32_t want = 1;
        const int64_t known_total = total_bytes.load(std::memory_order_relaxed);
        if (known_total < 0 || known_total > 64LL * 1024 * 1024) {
            if (target_ceiling >= 64) want = max_shards;
            else if (target_ceiling >= 32) want = std::min<uint32_t>(max_shards, 2u);
        }
        if (want <= active_shard_count.load(std::memory_order_acquire)) return;
        std::lock_guard slk(shard_spawn_mu);
        if (should_stop() || workers.size() >= want) return;
        while (workers.size() < want) {
            const uint32_t idx = static_cast<uint32_t>(workers.size());
            alive_workers.fetch_add(1, std::memory_order_acq_rel);
            try {
                workers.emplace_back([this, idx] { run_shard(idx); });
            } catch (...) {
                alive_workers.fetch_sub(1, std::memory_order_acq_rel);
                break;
            }
        }
        active_shard_count.store(static_cast<uint32_t>(workers.size()), std::memory_order_release);
        wake_all();
    }

    void stop_and_join() noexcept {
        stop_workers.store(true, std::memory_order_release);
        wake_all();
        io_slab_cv.notify_all();
        std::vector<std::thread> to_join;
        {
            std::lock_guard slk(shard_spawn_mu);
            to_join.swap(workers);
        }
        for (auto& w : to_join) if (w.joinable()) w.join();
        {
            std::lock_guard lk(io_mu);
            writer_stopping = true;
        }
        io_write_cv.notify_all();
        if (writer_thread.joinable()) writer_thread.join();
        {
            std::lock_guard lk(io_mu);
            free_slabs.clear();
            write_queue.clear();
        }
        {
            std::lock_guard lk(ka_mu);
            while (!shared_keepalive.empty()) {
                close_sock(shared_keepalive.front());
                shared_keepalive.pop_front();
                active_connections.fetch_sub(1, std::memory_order_relaxed);
            }
        }
        if (pool_lease_id) {
            process_resources().release_pool(pool_lease_id);
            pool_lease_id = 0;
        }
    }

    bool should_stop() const noexcept {
        if (stop_workers.load(std::memory_order_acquire)) return true;
        if (cfg.engine_stopping && cfg.engine_stopping->load(std::memory_order_relaxed)) return true;
        if (cfg.command && cfg.command->load(std::memory_order_relaxed) != 0) return true;
        return false;
    }

    void wake_all() noexcept {
        work_epoch.fetch_add(1, std::memory_order_release);
        for (auto& w : wakes) if (w) w->signal();
        shard_cv.notify_all();
    }

    void notify_reactor(bool force = false) noexcept {
        if (!cfg.wake_reactor) return;
        if (force) {
            cfg.wake_reactor();
            return;
        }
        const auto now = Clock::now();
        if (now - last_reactor_wake >= std::chrono::milliseconds(60)) {
            last_reactor_wake = now;
            cfg.wake_reactor();
        }
    }

    void set_terminal(FastHttpOutcome out, uint32_t err, std::string msg) {
        std::lock_guard lk(mu);
        if (outcome.load(std::memory_order_acquire) != static_cast<uint8_t>(FastHttpOutcome::RUNNING)) return;
        error_code = err;
        error_message = std::move(msg);
        outcome.store(static_cast<uint8_t>(out), std::memory_order_release);
        stop_workers.store(true, std::memory_order_release);
        wake_all();
        io_slab_cv.notify_all();
        notify_reactor(true);
    }

    // Acquire a reusable zero-copy slab from the bounded O(1) pool.
    // Returns nullptr only if stopping; waits cleanly on CV when disk is momentarily backpressured (0% CPU spin).
    std::unique_ptr<char[]> acquire_slab_blocking() {
        std::unique_lock lk(io_mu);
        if (free_slabs.empty() && allocated_slabs >= max_slabs && !should_stop()) {
            ++slab_waiters;
            while (free_slabs.empty() && allocated_slabs >= max_slabs && !should_stop()) {
                io_slab_cv.wait_for(lk, std::chrono::milliseconds(10));
            }
            --slab_waiters;
        }
        if (should_stop()) return nullptr;
        if (!free_slabs.empty()) {
            auto s = std::move(free_slabs.back());
            free_slabs.pop_back();
            return s;
        }
        ++allocated_slabs;
        lk.unlock();
        return std::make_unique_for_overwrite<char[]>(block_cap);
    }

    void return_slab(std::unique_ptr<char[]> slab) noexcept {
        if (!slab) return;
        bool wake_needed = false;
        {
            std::lock_guard lk(io_mu);
            free_slabs.push_back(std::move(slab));
            wake_needed = slab_waiters > 0;
        }
        if (wake_needed) io_slab_cv.notify_one();
    }

    void enqueue_write(std::unique_ptr<char[]> slab, uint64_t offset, uint32_t length) {
        pending_write_jobs.fetch_add(1, std::memory_order_release);
        bool wake_writer;
        {
            std::lock_guard lk(io_mu);
            wake_writer = write_queue.empty();
            inflight_writes.add(offset, offset + length);
            write_queue.push_back(WriteJob{std::move(slab), offset, length});
        }
        if (wake_writer) io_write_cv.notify_one();
    }

    // Dedicated single ordered disk writer thread:
    // Batch-pops queued slabs when backlogged and elevator-sorts by file offset to
    // keep high-concurrency pwrite() monotonic, while returning each slab immediately
    // after its write so network shards never stall waiting for an entire batch.
    void run_writer() noexcept {
        std::vector<BlockDigest> batch;
        batch.reserve(64);
        std::vector<WriteJob> local_jobs;
        local_jobs.reserve(8);
        while (true) {
            local_jobs.clear();
            {
                std::unique_lock lk(io_mu);
                io_write_cv.wait(lk, [&] { return !write_queue.empty() || writer_stopping; });
                if (write_queue.empty()) {
                    if (writer_stopping) break;
                    continue;
                }
                const size_t cap = use_stream_hash ? 1u : 8u;
                const size_t take = std::min<size_t>(write_queue.size(), cap);
                for (size_t i = 0; i < take; ++i) {
                    local_jobs.push_back(std::move(write_queue.front()));
                    write_queue.pop_front();
                }
            }

            if (local_jobs.size() > 1) {
                std::sort(local_jobs.begin(), local_jobs.end(),
                          [](const WriteJob& a, const WriteJob& b) noexcept { return a.offset < b.offset; });
            }

            bool failed = false;
            for (auto& job : local_jobs) {
                if (!failed) {
                    try {
                        const uint64_t h = block_digest_u64(std::string_view(job.slab.get(), job.length));
                        if (use_stream_hash && stream_hash_valid && stream_hash && job.offset == stream_hash_offset) {
                            stream_hash->update(job.slab.get(), job.length);
                            stream_hash_offset += job.length;
                        } else if (use_stream_hash) {
                            stream_hash_valid = false;
                        }
                        write_target_handle_at(file_handle, job.offset, job.slab.get(), job.length);
                        batch.push_back(BlockDigest{job.offset, job.length, h});
                    } catch (...) {
                        failed = true;
                    }
                }
                return_slab(std::move(job.slab));
            }

            const uint64_t n_done = static_cast<uint64_t>(local_jobs.size());
            const uint64_t rem = pending_write_jobs.fetch_sub(n_done, std::memory_order_acq_rel) - n_done;
            if (failed) {
                set_terminal(FastHttpOutcome::FAILED, TD_ERROR_STORAGE, "Destination write failed");
                continue;
            }
            if (rem == 0 || batch.size() >= 16) {
                commit_blocks_batch(batch);
            }
        }
        if (!batch.empty()) commit_blocks_batch(batch);
    }

    bool reserve_speed(uint64_t bytes) {
        const auto limit = cfg.task_speed_limit ? cfg.task_speed_limit->load(std::memory_order_relaxed) : 0;
        if (!limit) return process_resources().receive(bytes);
        std::lock_guard lk(speed_mu);
        const auto now = Clock::now();
        const double capacity = std::max(16384.0, static_cast<double>(limit) / 10.0);
        task_tokens = std::min(capacity, task_tokens + std::chrono::duration<double>(now - task_token_time).count() * static_cast<double>(limit));
        task_token_time = now;
        // Never debit the global bucket while the task itself cannot read yet.
        if (task_tokens < static_cast<double>(bytes) || !process_resources().receive(bytes)) return false;
        task_tokens -= static_cast<double>(bytes);
        return true;
    }

    bool is_speed_limited() const noexcept {
        if (cfg.task_speed_limit && cfg.task_speed_limit->load(std::memory_order_relaxed) > 0) return true;
        return process_resources().speed_limited();
    }

    bool ensure_resolved(ResolvedAddr& out, uint32_t& fail_err, std::string& fail_msg) {
        const uint64_t cur_epoch = cfg.network_epoch ? cfg.network_epoch->load(std::memory_order_relaxed) : 0;
        {
            std::lock_guard lk(mu);
            if (dns_done && dns_epoch == cur_epoch && !addrs.empty()) {
                out = addrs[next_addr++ % addrs.size()];
                return true;
            }
        }
        const auto t0 = Clock::now();
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        addrinfo* res = nullptr;
        const int rc = ::getaddrinfo(parsed.host.c_str(), parsed.port_str.c_str(), &hints, &res);
        const auto us = static_cast<uint64_t>(std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count()));
        if (rc != 0 || !res) {
            fail_err = TD_ERROR_NETWORK;
            fail_msg = "Host resolution failed";
            return false;
        }
        std::vector<ResolvedAddr> allowed;
        bool saw_any = false;
        for (addrinfo* p = res; p; p = p->ai_next) {
            if (!p->ai_addr || p->ai_addrlen > sizeof(sockaddr_storage)) continue;
            saw_any = true;
            if (!sockaddr_allowed(p->ai_addr, cfg.loopback)) continue;
            ResolvedAddr ra{};
            std::memcpy(&ra.storage, p->ai_addr, static_cast<size_t>(p->ai_addrlen));
            ra.length = static_cast<socklen_t>(p->ai_addrlen);
            ra.family = p->ai_family;
            ra.socktype = p->ai_socktype;
            ra.protocol = p->ai_protocol;
            allowed.push_back(ra);
        }
        ::freeaddrinfo(res);
        if (allowed.empty()) {
            if (saw_any) {
                fail_err = TD_ERROR_POLICY;
                fail_msg = "Destination rejected by network policy";
            } else {
                fail_err = TD_ERROR_NETWORK;
                fail_msg = "No address resolved";
            }
            return false;
        }
        std::lock_guard lk(mu);
        addrs = std::move(allowed);
        dns_done = true;
        dns_epoch = cur_epoch;
        dns_us = us;
        dns_us_sum.fetch_add(us, std::memory_order_relaxed);
        out = addrs[next_addr++ % addrs.size()];
        return true;
    }

    uint32_t current_ceiling_locked(Clock::time_point now) {
        uint32_t ceiling = (identity_checked && range_supported && (!etag.empty() || !cfg.expected_sha256.empty() || session_range_allowed))
            ? std::min(cfg.connections, cfg.host_limit)
            : 1u;
        if (ceiling > 2 && (cfg.auto_concurrency || cfg.slow_start) && !is_speed_limited()) {
            if (adaptive_cached_ceiling && now < next_adaptive_check) {
                ceiling = std::min(ceiling, adaptive_cached_ceiling);
            } else {
                uint32_t streaming = 0;
                double startup_sum = 0.0;
                uint32_t startup_n = 0;
                for (const auto& a : active_records) {
                    if (a->first_byte_at.load(std::memory_order_relaxed) != Clock::time_point{}) {
                        ++streaming;
                        startup_sum += std::chrono::duration<double>(a->first_byte_at.load(std::memory_order_relaxed) - a->started_at).count();
                        ++startup_n;
                    }
                }
                double startup_sec = startup_n ? (startup_sum / static_cast<double>(startup_n)) : source_speed.startup_seconds;
                const uint32_t act = static_cast<uint32_t>(active_records.size());
                ceiling = adaptive.update(now, ceiling, downloaded_bytes.load(std::memory_order_relaxed),
                                          act, 0, streaming, startup_sec, cfg.slow_start, cfg.auto_concurrency);
                adaptive_cached_ceiling = ceiling;
                next_adaptive_check = now + std::chrono::milliseconds(50);
            }
        }
        last_concurrency_target = ceiling;
        return ceiling;
    }

    static double active_effective_bps(const ActiveRecord& a, Clock::time_point now) noexcept {
        const auto first = a.first_byte_at.load(std::memory_order_relaxed);
        if (first == Clock::time_point{}) return 0.0;
        const double b = a.bps.load(std::memory_order_relaxed);
        if (b > 0.0) return b;
        const double since_first = std::chrono::duration<double>(now - first).count();
        const uint64_t bytes = a.body_bytes.load(std::memory_order_relaxed);
        if (since_first >= 0.05 && bytes > 0) return static_cast<double>(bytes) / since_first;
        return 0.0;
    }

    bool acquire_work(uint32_t shard_idx, size_t shard_active_count, Range& out_range,
                      bool& out_fresh_connect, std::shared_ptr<ActiveRecord>& out_rec,
                      uint64_t& out_lease, uint32_t& out_ceiling, bool& out_all_done) {
        out_all_done = false;
        out_ceiling = 1;
        const auto now = Clock::now();
        std::unique_lock lk(mu);
        if (outcome.load(std::memory_order_acquire) != static_cast<uint8_t>(FastHttpOutcome::RUNNING)) return false;

        if (total >= 0 && coverage.bytes() == static_cast<uint64_t>(total) && active_records.empty() &&
            pending_write_jobs.load(std::memory_order_acquire) == 0) {
            out_all_done = true;
            return false;
        }
        if (coverage.bytes() > 0 && etag.empty() && cfg.expected_sha256.empty() && !identity_checked) {
            lk.unlock();
            set_terminal(FastHttpOutcome::FAILED, TD_ERROR_IDENTITY_UNVERIFIABLE, "Resume identity cannot be verified; saved bytes retained");
            return false;
        }

        if (!identity_checked) {
            if (probe_in_flight || shard_idx != 0) return false;
        }

        const uint32_t ceiling = current_ceiling_locked(now);
        out_ceiling = ceiling;
        const uint32_t total_active = static_cast<uint32_t>(active_records.size());
        if (total_active >= ceiling) return false;

        const uint32_t sc = active_shard_count.load(std::memory_order_acquire);
        const uint32_t shard_share = (ceiling + sc - 1) / sc;
        if (sc > 1 && shard_active_count >= shard_share) return false;

        if (rebuild_occupied) {
            occupied = coverage;
            for (const auto& a : active_records)
                occupied.add(a->begin, a->end.load(std::memory_order_relaxed));
            std::lock_guard iolk(io_mu);
            occupied.merge(inflight_writes);
            rebuild_occupied = false;
        }
        for (const auto& [begin, retry] : range_retries) {
            if (retry.ready_at <= now) continue;
            if (ceiling == 1) return false;
            occupied.add(begin, retry.end);
            rebuild_occupied = true; // temporary exclusion until ready_at
        }

        const uint64_t lim = total >= 0 ? static_cast<uint64_t>(total) : kMaxOffset;
        uint64_t req_window = lim;
        if (!whole_file) {
            if (caller_known_size && total > 0 && !source_speed.fresh(now)) {
                req_window = discovery_span_for_size(static_cast<uint64_t>(total), cfg.connections,
                                                     cfg.window, kMaxOffset);
            } else if (total < 0) {
                req_window = discovery_span(cfg.connections, cfg.window, kMaxOffset);
            } else if (total > 0 && ceiling > 1) {
                if (!cfg.dynamic_split) {
                    req_window = std::max<uint64_t>(65536ULL, cfg.window);
                } else {
                    uint64_t span_cap = cfg.window >= 1024ULL * 1024
                        ? std::min<uint64_t>(cfg.window, 64ULL * 1024 * 1024)
                        : 32ULL * 1024 * 1024;
                    const SourceEstimate* sample = source_speed.fresh(now) ? &source_speed : nullptr;
#ifdef _WIN32
                    // Avoid far-ahead NTFS zero filling on low-latency sources.
                    // A sum of live TTFBs divided by *completed* requests made
                    // this decision fluctuate with the number of busy sockets.
                    if (short_startup && ceiling <= 64)
                        span_cap = std::min<uint64_t>(span_cap, 4ULL * 1024 * 1024);
#endif
                    const uint64_t span_occupied = (finished_requests.load(std::memory_order_relaxed) == 0 && lim < 16ULL * 1024 * 1024)
                        ? coverage.bytes()
                        : occupied.bytes();
                    const uint32_t span_active = (finished_requests.load(std::memory_order_relaxed) == 0 && lim < 16ULL * 1024 * 1024)
                        ? 0u
                        : total_active;
                    req_window = transfer_span(lim, span_occupied, ceiling, span_active, sample, now, span_cap);
                    // Prevent high-concurrency runs from fragmenting into tiny sub-equal spans
                    // while shards are still ramping up Wave-1 connections.
                    if (ceiling >= 32 && lim >= 16ULL * 1024 * 1024 && !(cfg.auto_concurrency || cfg.slow_start)) {
                        const uint64_t fair = (lim + ceiling - 1) / ceiling;
                        const uint64_t equal_share = (ceiling >= 128 || fair < 1024 * 1024) ? fair : ((fair + 4095ULL) & ~4095ULL);
                        req_window = std::max(req_window, std::min(equal_share, span_cap));
                    }
                    const uint32_t max_c = std::min(cfg.connections, cfg.host_limit);
                    if ((cfg.auto_concurrency || cfg.slow_start) && ceiling < max_c && !sample) {
                        const uint32_t probe_slots = std::min(max_c, std::max<uint32_t>(ceiling * 2u, 8u));
                        const uint64_t cap_share = std::clamp<uint64_t>((lim + probe_slots - 1) / probe_slots, 512ULL * 1024, 8ULL * 1024 * 1024);
                        const uint64_t aligned = ((cap_share + 65535ULL) / 65536ULL) * 65536ULL;
                        req_window = std::min(req_window, std::min(aligned, span_cap));
                    }
                }
            }
        }

        uint64_t lease = 0;
        auto gap = occupied.gap(lim, req_window);
        if (!gap) {
            if (cfg.tail_assist && identity_checked && range_supported && !whole_file && total > 0 &&
                now >= next_tail_check) {
                next_tail_check = now + std::chrono::milliseconds(125);
                gap = try_split_tail_locked(now, lease);
            }
            if (!gap) return false;
        }

        if (auto it = range_retries.lower_bound(gap->begin); it != range_retries.end()) {
            const uint64_t boundary = (it->first == gap->begin) ? it->second.end : it->first;
            if (boundary > gap->begin) gap->end = std::min(gap->end, boundary);
        }

        if (!lease) lease = acquire_connection();
        if (!lease) return false;

        if (!identity_checked) probe_in_flight = true;
        out_fresh_connect = range_retries.contains(gap->begin) || fresh_connect_offsets.erase(gap->begin) > 0;
        out_range = *gap;
        out_lease = lease;

        auto rec = std::make_shared<ActiveRecord>();
        rec->id = next_active_id++;
        rec->begin = gap->begin;
        rec->cursor.store(gap->begin, std::memory_order_relaxed);
        rec->end.store(gap->end, std::memory_order_relaxed);
        rec->started_at = now;
        active_records.push_back(rec);
        occupied.add(gap->begin, gap->end);
        out_rec = std::move(rec);

        last_range_bytes = (gap->end == kMaxOffset) ? 0 : (gap->end - gap->begin);
        request_count.fetch_add(1, std::memory_order_relaxed);
        const uint32_t act_now = active_requests.fetch_add(1, std::memory_order_relaxed) + 1;
        uint32_t prev_pk = peak_active_requests.load(std::memory_order_relaxed);
        while (act_now > prev_pk && !peak_active_requests.compare_exchange_weak(prev_pk, act_now, std::memory_order_relaxed)) {}
        return true;
    }

    uint64_t acquire_connection() {
        const uint64_t payload_lease = pool_lease_id != 0
            ? ResourceDomain::fast_request_buffer_bytes
            : ResourceDomain::request_buffer_bytes;
        return process_resources().acquire(cfg.budget_key, cfg.host_limit, 1, payload_lease);
    }

    std::optional<Range> try_split_tail_locked(Clock::time_point now, uint64_t& lease) {
        if (is_speed_limited()) return std::nullopt;
        const bool high_concurrency = std::min(cfg.connections, cfg.host_limit) >= 32;
        const bool large_file = total >= 16LL * 1024 * 1024;
        const uint8_t max_splits = large_file ? 10 : 6;
        const uint64_t min_remaining = large_file ? (64ULL * 1024) : 16384ULL;

        std::vector<double> live;
        double ref_startup = source_speed.fresh(now) ? source_speed.startup_seconds : 0.0;
        for (const auto& a : active_records) {
            const auto first = a->first_byte_at.load(std::memory_order_relaxed);
            const auto last = a->last_body_at.load(std::memory_order_relaxed);
            if (!a->headers_ready.load(std::memory_order_relaxed) || first == Clock::time_point{}) continue;
            const double age = std::chrono::duration<double>(now - first).count();
            const uint64_t bb = a->body_bytes.load(std::memory_order_relaxed);
            const bool recent_io = last != Clock::time_point{} && (now - last) < std::chrono::seconds(1);
            if (recent_io && age >= 0.15 && bb >= 32768) {
                const double b = active_effective_bps(*a, now);
                if (b > 0.0) live.push_back(b);
                const double st = std::max(0.005, std::chrono::duration<double>(first - a->started_at).count());
                if (ref_startup == 0.0 || st < ref_startup) ref_startup = st;
            }
        }
        double ref_speed = source_speed.fresh(now) ? source_speed.bytes_per_second : 0.0;
        if (!live.empty()) {
            auto rank = live.begin() + (live.size() * 3) / 4;
            std::nth_element(live.begin(), rank, live.end());
            const double live_fast = *rank;
            if (live.size() >= 4) ref_speed = live_fast;
            else ref_speed = ref_speed > 0.0 ? std::max(live_fast, ref_speed * 0.60) : live_fast;
        }

        std::shared_ptr<ActiveRecord> best;
        double best_eta = -1.0;
        uint64_t best_cut = 0;
        for (auto& a : active_records) {
            const auto first = a->first_byte_at.load(std::memory_order_relaxed);
            const auto last = a->last_body_at.load(std::memory_order_relaxed);
            if (!a->headers_ready.load(std::memory_order_relaxed) || first == Clock::time_point{}) continue;
            const uint64_t cur = a->cursor.load(std::memory_order_relaxed);
            const uint64_t end = a->end.load(std::memory_order_relaxed);
            if (cur >= end) continue;
            const uint64_t remaining = end - cur;
            if (a->tail_splits >= max_splits || remaining < min_remaining) continue;
            if (a->last_tail_split_at != Clock::time_point{} && (now - a->last_tail_split_at) < std::chrono::milliseconds(120)) continue;

            const double measured_bps = active_effective_bps(*a, now);
            const double idle_sec = last != Clock::time_point{} ? std::chrono::duration<double>(now - last).count() : 0.0;
            // Never split a healthy fresh connection before it has a real speed measurement!
            if (measured_bps <= 0.0 && idle_sec < 0.35) continue;

            const double slow_bps = std::max(1.0, measured_bps);
            const bool has_sample = ref_speed > 0.0;
            if (!has_sample && (a->tail_splits || active_records.size() != 1 || a->begin != 0 || end != static_cast<uint64_t>(total))) continue;

            const double first_st = std::chrono::duration<double>(first - a->started_at).count();
            const double startup = std::max(0.005, ref_startup > 0.0 ? ref_startup : first_st);
            const double helper_startup = (large_file && finished_requests.load(std::memory_order_relaxed) > 0) ? std::min(startup, 0.15) : startup;
            const double eta = static_cast<double>(remaining) / slow_bps;
            const double age = std::chrono::duration<double>(now - first).count();
            const bool outlier = large_file && has_sample && measured_bps > 0 && ref_speed >= slow_bps * 6.0 && a->body_bytes.load(std::memory_order_relaxed) >= 8192;
            if (high_concurrency) {
                const bool slow_tail = age >= (active_records.size() <= 6 ? 1.0 : 0.5) &&
                    has_sample && measured_bps > 0 && ref_speed >= 2.5 * slow_bps;
                if (eta < 1.0 || (!outlier && !slow_tail)) continue;
            }
            if (large_file) {
                if (has_sample && !outlier && ref_speed < slow_bps * 2.5 && eta < 0.85) continue;
                if (age < std::max(!outlier ? 0.25 : 0.15, helper_startup * 1.5) || eta <= std::max(has_sample ? 0.30 : 0.25, helper_startup * 2.0)) continue;
            } else {
                if (age < std::max(0.18, startup * 2.5) || eta <= std::max(has_sample ? 0.20 : 0.25, startup * 3.5)) continue;
            }
            const double fast = has_sample ? ref_speed : slow_bps;
            const uint64_t min_keep = outlier
                ? static_cast<uint64_t>(std::clamp(slow_bps * helper_startup, 16384.0, 131072.0))
                : (large_file ? std::clamp<uint64_t>(remaining / 5, 32ULL * 1024, 512ULL * 1024) : (remaining >= 131072 ? 32768ULL : 8192ULL));
            if (remaining <= min_keep * 2) continue;
            uint64_t retained = min_keep;
            if (measured_bps > 0.0 && slow_bps >= fast * 0.15) {
                const double share = slow_bps * (remaining + fast * helper_startup) / (slow_bps + fast);
                retained = std::clamp<uint64_t>(static_cast<uint64_t>(share), min_keep, remaining - min_keep);
            }
            const double joint_eta = std::max(static_cast<double>(retained) / slow_bps, helper_startup + static_cast<double>(remaining - retained) / fast);
            const double min_gain = large_file ? std::max(0.12, helper_startup * 0.6) : std::max(0.075, startup);
            if (eta - joint_eta < min_gain) continue;
            if (large_file && joint_eta > eta * 0.86) continue;
            if (eta > best_eta) {
                best = a;
                best_eta = eta;
                best_cut = cur + retained;
            }
        }
        if (!best) return std::nullopt;
        std::lock_guard boundary(best->boundary);
        const uint64_t old_end = best->end.load(std::memory_order_relaxed);
        const uint64_t cur_now = std::max(best->cursor.load(std::memory_order_relaxed),
                                          best->begin + best->body_bytes.load(std::memory_order_relaxed));
        const uint64_t cut = std::max<uint64_t>(best_cut, cur_now + 16384ULL);
        if (cut >= old_end) return std::nullopt;
        // A busy shared budget must not strand the old request's suffix.
        lease = acquire_connection();
        if (!lease) return std::nullopt;
        best->end.store(cut, std::memory_order_release);
        rebuild_occupied = true;
        best->tail_cut.store(true, std::memory_order_release);
        best->last_tail_split_at = now;
        ++best->tail_splits;
        ++tail_handoffs;
        return Range{cut, old_end};
    }

    void check_completion_locked(bool& out_completed) {
        if (total >= 0 && coverage.bytes() == static_cast<uint64_t>(total) &&
            active_records.empty() && pending_write_jobs.load(std::memory_order_acquire) == 0) {
            out_completed = true;
        }
    }

    void commit_blocks_batch(std::vector<BlockDigest>& batch) {
        if (batch.empty()) return;
        std::vector<BlockDigest> tdj_to_write;
        Saved tdj_saved{};
        bool completed_now = false;
        {
            std::lock_guard lk(mu);
            for (const auto& b : batch) {
                coverage.add(b.offset, b.offset + b.length);
                uncommitted_blocks.push_back(b);
            }
            if (pending_write_jobs.load(std::memory_order_acquire) == 0) {
                std::lock_guard iolk(io_mu);
                if (write_queue.empty()) inflight_writes.clear();
            }
            const uint64_t cov_bytes = coverage.bytes();
            downloaded_bytes.store(cov_bytes, std::memory_order_relaxed);

            if (cfg.journal && !uncommitted_blocks.empty()) {
                const auto now = Clock::now();
                const uint64_t delta = cov_bytes > tdj_flushed_bytes ? (cov_bytes - tdj_flushed_bytes) : 0;
                const auto elapsed = now - last_tdj_flush;
                const bool small_file = total > 0 && total <= 64LL * 1024 * 1024;
                const bool due = (small_file && delta >= 1024ULL * 1024 && elapsed >= std::chrono::milliseconds(150)) ||
                                 (delta >= 4ULL * 1024 * 1024 && elapsed >= std::chrono::milliseconds(250)) ||
                                 (delta > 0 && elapsed >= std::chrono::milliseconds(500));
                if (due) {
                    tdj_to_write.swap(uncommitted_blocks);
                    tdj_saved = Saved{cfg.target_path, etag, cfg.expected_sha256, validator_origin, cov_bytes, total};
                    tdj_flushed_bytes = cov_bytes;
                    last_tdj_flush = now;
                }
            }
            check_completion_locked(completed_now);
        }
        batch.clear();
        if (!tdj_to_write.empty() && cfg.journal) {
            try {
                cfg.journal->append_fast(cfg.key, tdj_saved, tdj_to_write);
                durable_bytes.store(tdj_saved.durable, std::memory_order_relaxed);
            } catch (...) {
                std::lock_guard lk(mu);
                uncommitted_blocks.insert(uncommitted_blocks.begin(), tdj_to_write.begin(), tdj_to_write.end());
            }
        }
        if (completed_now) {
            set_terminal(FastHttpOutcome::COMPLETED, TD_ERROR_NONE, "");
        } else {
            notify_reactor(false);
        }
    }

    void release_active(const std::shared_ptr<ActiveRecord>& rec, uint64_t lease_id,
                        bool ok, bool network_err, bool reused, uint64_t body_bytes,
                        uint64_t range_begin, uint64_t cursor_now, uint64_t range_end,
                        Clock::time_point started_at, Clock::time_point first_byte_at,
                        bool was_forbid_reuse, bool reschedule = false) {
        if (lease_id) process_resources().release(lease_id);
        active_requests.fetch_sub(1, std::memory_order_relaxed);
        finished_requests.fetch_add(1, std::memory_order_relaxed);

        bool all_done = false;
        bool wake_peers = false;
        uint32_t fail_err = TD_ERROR_NONE;
        std::string fail_msg;

        {
            std::lock_guard lk(mu);
            std::erase_if(active_records, [&](const auto& a) { return a.get() == rec.get(); });
            if (!ok || cursor_now != rec->end.load(std::memory_order_relaxed))
                rebuild_occupied = true;
            if (!identity_checked) probe_in_flight = false;

            if (ok) {
                if (total < 0) {
                    total = static_cast<int64_t>(cursor_now);
                    total_bytes.store(total, std::memory_order_relaxed);
                }
                if (body_bytes == 0 && total != 0 && cursor_now == range_begin) {
                    fail_err = TD_ERROR_RANGE;
                    fail_msg = "Response made no progress";
                } else {
                    range_retries.erase(range_begin);
                    if (body_bytes >= 4096 && first_byte_at != Clock::time_point{} &&
                        !(total >= 1024 * 1024 && cfg.connections > 1 && range_begin == 0 && body_bytes <= 65536)) {
                        const auto now = Clock::now();
                        const double sec = std::max(0.001, std::chrono::duration<double>(now - first_byte_at).count());
                        const double measured = static_cast<double>(body_bytes) / sec;
                        if (!was_forbid_reuse) {
                            const double startup = std::chrono::duration<double>(first_byte_at - started_at).count();
                            source_speed.observe(measured, startup, now, body_bytes);
                        }
                    }
                    check_completion_locked(all_done);
                    if (!all_done) wake_peers = true;
                }
            } else if (reschedule) {
                rebuild_occupied = true;
                wake_peers = true;
            } else if (network_err) {
                uint32_t attempts = 0;
                if (auto prev = range_retries.find(range_begin); prev != range_retries.end()) {
                    attempts = prev->second.attempts;
                    range_retries.erase(prev);
                }
                auto& retry = range_retries[cursor_now];
                retry.attempts = std::max(retry.attempts, attempts) + 1;
                if (retry.attempts > cfg.retry_count) {
                    fail_err = TD_ERROR_NETWORK;
                    fail_msg = "Network retry limit reached; saved bytes retained";
                } else {
                    retry.end = range_end;
                    if (retry.attempts == 1 && reused && body_bytes == 0) {
                        retry.ready_at = {};
                    } else if (body_bytes > 0) {
                        const uint64_t delay = retry.attempts == 1 ? 25u : (retry.attempts == 2 ? 100u : (250u << std::min(retry.attempts - 2, 4u)));
                        retry.ready_at = Clock::now() + std::chrono::milliseconds(delay);
                    } else {
                        retry.ready_at = Clock::now() + std::chrono::milliseconds(125u << std::min(retry.attempts, 5u));
                    }
                    wake_peers = true;
                }
            }
        }

        if (fail_err != TD_ERROR_NONE) {
            set_terminal(FastHttpOutcome::FAILED, fail_err, std::move(fail_msg));
        } else if (all_done) {
            set_terminal(FastHttpOutcome::COMPLETED, TD_ERROR_NONE, "");
        } else if (wake_peers && active_shard_count.load(std::memory_order_relaxed) > 1) {
            wake_all();
        }
    }

    int process_response_headers(Conn& c, const char* hdr_data, size_t hdr_len) {
        std::string_view all(hdr_data, hdr_len);
        const auto crlf = all.find("\r\n");
        if (crlf == std::string_view::npos) return 1;
        std::string_view status_line = all.substr(0, crlf);
        if (!status_line.starts_with("HTTP/1.")) return 1;
        const auto sp = status_line.find(' ');
        if (sp == std::string_view::npos || sp + 4 > status_line.size()) return 1;
        uint64_t code = 0;
        if (!parse_u64(status_line.substr(sp + 1, 3), code)) return 1;
        c.status = static_cast<long>(code);
        http_status.store(static_cast<uint32_t>(code), std::memory_order_relaxed);

        if (c.status >= 300 && c.status < 400) return 1;
        if (c.status == 429 || c.status == 503) {
            uint64_t retry_ms = 0;
            size_t p2 = crlf + 2;
            while (p2 < all.size()) {
                const auto nx = all.find("\r\n", p2);
                if (nx == std::string_view::npos || nx == p2) break;
                std::string_view ln = all.substr(p2, nx - p2);
                p2 = nx + 2;
                const auto col = ln.find(':');
                if (col == std::string_view::npos) continue;
                if (lower_copy(ln.substr(0, col)) == "retry-after") {
                    uint64_t secs = 0;
                    if (parse_u64(trim_copy(ln.substr(col + 1)), secs)) {
                        retry_ms = std::min<uint64_t>(secs, 86400ULL) * 1000ULL;
                    }
                }
            }
            std::lock_guard lk(mu);
            if (!fallback_http_status) {
                fallback_http_status = static_cast<uint32_t>(c.status);
                fallback_retry_ms = retry_ms;
            }
            return 1;
        }
        if (c.status == 403 || c.status == 404) {
            bool retry = false;
            {
                std::lock_guard lk(mu);
                if (!identity_checked || !range_supported || whole_file || !c.assigned.begin) return 1;
                if (cfg.retry_count && !range_retries.contains(c.assigned.begin) &&
                    rejected_ranges < std::clamp(cfg.connections / 8u, 1u, 64u) &&
                    lower_copy(all).find("\r\nretry-after:") == std::string::npos) {
                    ++rejected_ranges;
                    range_retries[c.assigned.begin] = {1, c.assigned.end, Clock::now() + std::chrono::milliseconds(200)};
                    retry = true;
                }
            }
            if (!retry) {
                const bool auth = c.status == 403;
                set_terminal(FastHttpOutcome::FAILED, auth ? TD_ERROR_AUTH : TD_ERROR_HTTP,
                             auth ? "Source authentication or authorization failed" : "Source returned an HTTP error");
            }
            return 2;
        }
        if (c.status == 401 || c.status == 416) return 1;
        if (c.status < 200 || c.status >= 300) return 1;

        c.keep_alive = status_line.starts_with("HTTP/1.1");
        c.has_content_length = false;
        c.expected_body_len = 0;
        c.etag.clear();
        c.content_range.clear();

        size_t pos = crlf + 2;
        while (pos < all.size()) {
            const auto next = all.find("\r\n", pos);
            if (next == std::string_view::npos || next == pos) break;
            std::string_view line = all.substr(pos, next - pos);
            pos = next + 2;
            const auto colon = line.find(':');
            if (colon == std::string_view::npos) continue;
            const auto key = lower_copy(line.substr(0, colon));
            const auto val = trim_copy(line.substr(colon + 1));
            if (key == "transfer-encoding") {
                return 1;
            } else if (key == "content-encoding") {
                if (lower_copy(val) != "identity") return 1;
            } else if (key == "connection") {
                const auto lv = lower_copy(val);
                if (lv.find("close") != std::string::npos) c.keep_alive = false;
                else if (lv.find("keep-alive") != std::string::npos) c.keep_alive = true;
            } else if (key == "etag") {
                c.etag = val;
            } else if (key == "content-range") {
                c.content_range = val;
            } else if (key == "content-length") {
                uint64_t cl = 0;
                if (!parse_u64(val, cl)) return 1;
                if (c.has_content_length && c.expected_body_len != cl) return 1;
                c.has_content_length = true;
                c.expected_body_len = cl;
            }
        }

#ifdef _WIN32
        const auto header_time = Clock::now();
#endif
        uint32_t err = TD_ERROR_NONE;
        std::string msg;
        bool wake_peers = false;
        bool empty_done = false;
        {
            std::lock_guard lk(mu);
            if (c.status == 206) {
                unsigned long long start = 0, end = 0, tot = 0;
                int consumed = 0;
                const uint64_t req_end_limit = (c.assigned.end == kMaxOffset || cfg.source_offset > kMaxOffset - c.assigned.end)
                    ? kMaxOffset
                    : (cfg.source_offset + c.assigned.end);
                if (std::sscanf(c.content_range.c_str(), "bytes %llu-%llu/%llu%n", &start, &end, &tot, &consumed) != 3 ||
                    consumed != static_cast<int>(c.content_range.size()) ||
                    start != cfg.source_offset + c.assigned.begin ||
                    end < start || end >= tot || end >= req_end_limit ||
                    tot > kMaxOffset ||
                    (cfg.source_length >= 0 && tot < cfg.source_offset + static_cast<uint64_t>(cfg.source_length))) {
                    err = TD_ERROR_RANGE; msg = "Invalid Content-Range";
                } else if (total >= 0 && cfg.source_length < 0 && total != static_cast<int64_t>(tot)) {
                    err = TD_ERROR_SOURCE_CHANGED; msg = "Source length changed";
                } else {
                    const uint64_t span_len = end - start + 1;
                    if (c.has_content_length && c.expected_body_len != span_len) {
                        err = TD_ERROR_RANGE; msg = "Invalid Content-Range";
                    } else {
                        c.has_content_length = true;
                        c.expected_body_len = span_len;
                        total = cfg.source_length >= 0 ? cfg.source_length : static_cast<int64_t>(tot);
                        total_bytes.store(total, std::memory_order_relaxed);
                        if (c.assigned.end != end + 1 - cfg.source_offset) rebuild_occupied = true;
                        c.assigned.end = end + 1 - cfg.source_offset;
                        c.active->end.store(c.assigned.end, std::memory_order_release);
                        range_supported = true;
                    }
                }
            } else if (c.status == 200) {
                if (cfg.source_length >= 0 || c.assigned.begin > 0 || coverage.bytes() > 0) {
                    err = TD_ERROR_RANGE; msg = "Server ignored requested Range";
                } else {
                    if (c.has_content_length) {
                        if (total >= 0 && (coverage.bytes() > 0 || cfg.expected_length >= 0) && total != static_cast<int64_t>(c.expected_body_len)) {
                            err = TD_ERROR_SOURCE_CHANGED; msg = "Source length changed";
                        } else {
                            total = static_cast<int64_t>(c.expected_body_len);
                            total_bytes.store(total, std::memory_order_relaxed);
                        }
                    }
                    if (err == TD_ERROR_NONE) {
                        whole_file = true;
                        range_supported = false;
                        rebuild_occupied = true;
                        c.assigned.end = total >= 0 ? static_cast<uint64_t>(total) : kMaxOffset;
                        c.active->end.store(c.assigned.end, std::memory_order_release);
                        if (total == 0) empty_done = true;
                    }
                }
            } else {
                err = TD_ERROR_HTTP; msg = "Unexpected success response";
            }

            if (err == TD_ERROR_NONE && cfg.expected_sha256.empty()) {
                const bool has_cov = coverage.bytes() > 0;
                const bool parallel_range = identity_checked && c.status == 206;
                if ((has_cov || parallel_range) && !etag.empty() && etag != c.etag) {
                    err = TD_ERROR_SOURCE_CHANGED; msg = "Source validator changed";
                } else if ((has_cov || parallel_range) && (validator_origin != cfg.source_identity || (etag.empty() && !session_range_allowed))) {
                    err = TD_ERROR_IDENTITY_UNVERIFIABLE; msg = "Resume identity cannot be verified";
                }
            }

            const bool allow_unvalidated = !whole_file && (!cfg.representation_id.empty() || cfg.connections > 1);
            if (err == TD_ERROR_NONE && c.status == 206 && !whole_file && coverage.bytes() == 0 &&
                cfg.expected_sha256.empty() && (c.etag.empty() || c.etag.rfind("W/", 0) == 0) && !allow_unvalidated) {
                return 1;
            }

            if (err == TD_ERROR_NONE) {
                if (!cfg.internal && total > 0 && !disk_space_checked && (!cfg.maximum_bytes || static_cast<uint64_t>(total) <= cfg.maximum_bytes)) {
                    const uint64_t existing = coverage.bytes();
                    const uint64_t needed = static_cast<uint64_t>(total) > existing ? static_cast<uint64_t>(total) - existing : 0;
                    if (needed > 0 && available_disk_space(native_path(fs::path(std::u8string(reinterpret_cast<const char8_t*>(cfg.target_path.data()), cfg.target_path.size())))) < needed) {
                        err = TD_ERROR_STORAGE; msg = "Insufficient disk space";
                    } else {
                        disk_space_checked = true;
                    }
                }
                if (err == TD_ERROR_NONE && !preallocated && cfg.file && total >= 4LL * 1024 * 1024) {
                    preallocate_target(cfg.file, static_cast<uint64_t>(total));
                    preallocated = true;
                }
                if (err == TD_ERROR_NONE) {
                    if (etag.empty() && !c.etag.empty() && c.etag.rfind("W/", 0) != 0) etag = c.etag;
                    if (etag.empty() && cfg.expected_sha256.empty() && c.status == 206 && coverage.bytes() == 0 && allow_unvalidated) session_range_allowed = true;
                    validator_origin = cfg.source_identity;
                    const bool first_verified = !identity_checked;
#ifdef _WIN32
                    // Measure before body dispatch. The first body sample can arrive
                    // after preallocation and several peers have already started.
                    if (first_verified)
                        short_startup = header_time - c.started_at < std::chrono::milliseconds(15);
#endif
                    identity_checked = true;
                    probe_in_flight = false;
                    if (first_verified && range_supported && cfg.connections > 1) wake_peers = true;
                }
            }
        }

        if (err != TD_ERROR_NONE) {
            set_terminal(FastHttpOutcome::FAILED, err, std::move(msg));
            return 2;
        }
        c.active->headers_ready.store(true, std::memory_order_release);
        if (wake_peers) wake_all();
        return empty_done ? 3 : 0;
    }

    std::string build_request(const Range& r) const {
        std::string req;
        req.reserve(512);
        req += "GET ";
        req += parsed.target;
        req += " HTTP/1.1\r\nHost: ";
        req += parsed.host_header;
        req += "\r\nAccept-Encoding: identity\r\nConnection: keep-alive\r\n";
        bool has_ua = false;
        for (const auto& [k, v] : cfg.headers) {
            if (lower_copy(k) == "user-agent") has_ua = true;
            req += k; req += ": "; req += v; req += "\r\n";
        }
        if (!has_ua) {
            req += "User-Agent: TurboDL/";
            req += cfg.version_string;
            req += "\r\n";
        }
        if (!whole_file || cfg.source_length >= 0) {
            req += "Range: bytes=";
            req += std::to_string(cfg.source_offset + r.begin);
            req += "-";
            if (r.end != kMaxOffset) req += std::to_string(cfg.source_offset + r.end - 1);
            req += "\r\n";
        }
        if (r.begin > 0 && !etag.empty()) {
            req += "If-Range: ";
            req += etag;
            req += "\r\n";
        }
        req += "\r\n";
        return req;
    }

    // Zero-copy async submit: hands the already-filled slab straight to the single writer thread.
    bool submit_slab_write(Conn& c, std::unique_ptr<char[]> slab, size_t len) {
        std::unique_lock boundary(c.active->boundary, std::defer_lock);
        if (max_shards > 1) boundary.lock();
        const auto end = c.active->end.load(std::memory_order_acquire);
        const auto remaining = end > c.cursor ? end - c.cursor : 0;
        if (len > remaining) {
            len = static_cast<size_t>(remaining);
            c.forbid_reuse = true;
        }
        if (len == 0) {
            return_slab(std::move(slab));
            return true;
        }
        const uint64_t write_off = c.cursor;
        if (cfg.maximum_bytes && (write_off > cfg.maximum_bytes || len > cfg.maximum_bytes - write_off)) {
            if (boundary.owns_lock()) boundary.unlock();
            return_slab(std::move(slab));
            set_terminal(FastHttpOutcome::FAILED, TD_ERROR_POLICY, "Response exceeds task byte limit");
            return false;
        }
        c.cursor += len;
        c.body_bytes += len;
        c.active->cursor.store(c.cursor, std::memory_order_relaxed);
        c.active->body_bytes.store(c.body_bytes, std::memory_order_relaxed);
        if (boundary.owns_lock()) boundary.unlock();
        wire_bytes.fetch_add(len, std::memory_order_relaxed);
        enqueue_write(std::move(slab), write_off, static_cast<uint32_t>(len));
        return true;
    }

    bool submit_copy_write(Conn& c, const char* data, size_t len) {
        if (len == 0) return true;
        auto slab = acquire_slab_blocking();
        if (!slab) return false;
        std::memcpy(slab.get(), data, len);
        return submit_slab_write(c, std::move(slab), len);
    }

    void update_conn_rate(Conn& c, Clock::time_point now) {
        c.last_io_at = now;
        c.active->last_body_at.store(now, std::memory_order_relaxed);
        const uint64_t live_body = c.body_bytes + c.buffered();
        c.active->body_bytes.store(live_body, std::memory_order_relaxed);
        if (c.first_byte_at == Clock::time_point{}) {
            c.first_byte_at = now;
            c.sample_at = now;
            c.active->first_byte_at.store(now, std::memory_order_relaxed);
            const auto fb_us = static_cast<uint64_t>(std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::microseconds>(now - c.started_at).count()));
            first_byte_us_sum.fetch_add(fb_us, std::memory_order_relaxed);
            uint64_t expected_zero = 0;
            const auto task_fb = static_cast<uint64_t>(std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::microseconds>(now - cfg.submitted_at).count()));
            task_first_byte_us.compare_exchange_strong(expected_zero, task_fb, std::memory_order_relaxed);
            transfer_started.store(true, std::memory_order_release);
        }
        const double sec = std::chrono::duration<double>(now - c.sample_at).count();
        if (sec >= 0.08) {
            const double inst = static_cast<double>(live_body > c.sampled_bytes ? (live_body - c.sampled_bytes) : 0) / sec;
            c.bps = c.bps <= 0.0 ? inst : (0.55 * c.bps + 0.45 * inst);
            c.active->bps.store(c.bps, std::memory_order_relaxed);
            c.sampled_bytes = live_body;
            c.sample_at = now;
        }
    }

    void run_shard(uint32_t shard_idx) noexcept {
        struct AliveGuard {
            Impl* self;
            ~AliveGuard() {
                if (self->alive_workers.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                    self->notify_reactor(true);
                }
            }
        } guard{this};

        std::vector<std::unique_ptr<Conn>> conns;
#ifdef _WIN32
        std::vector<WSAPOLLFD> pfds;
#elif !defined(__linux__)
        std::vector<pollfd> pfds;
#endif
#ifndef __linux__
        std::vector<Conn*> map_c;
#endif
        uint64_t last_epoch = cfg.network_epoch ? cfg.network_epoch->load(std::memory_order_relaxed) : 0;

#ifdef __linux__
        const int epfd = ::epoll_create1(EPOLL_CLOEXEC);
        if (epfd >= 0 && wakes[shard_idx]->efd >= 0) {
            epoll_event ev{};
            ev.events = EPOLLIN;
            ev.data.ptr = nullptr;
            ::epoll_ctl(epfd, EPOLL_CTL_ADD, wakes[shard_idx]->efd, &ev);
        }
        auto ep_sync = [&](Conn& c, uint32_t want) {
            if (epfd < 0 || c.fd == kInvalidSock) return;
            if (c.registered && c.current_events == want) return;
            epoll_event ev{};
            ev.events = want;
            ev.data.ptr = &c;
            if (!c.registered) {
                if (::epoll_ctl(epfd, EPOLL_CTL_ADD, c.fd, &ev) == 0) {
                    c.registered = true;
                    c.current_events = want;
                }
            } else {
                if (::epoll_ctl(epfd, EPOLL_CTL_MOD, c.fd, &ev) == 0) {
                    c.current_events = want;
                }
            }
        };
        auto ep_del = [&](Conn& c) {
            if (epfd >= 0 && c.registered && c.fd != kInvalidSock) {
                ::epoll_ctl(epfd, EPOLL_CTL_DEL, c.fd, nullptr);
            }
            c.registered = false;
            c.current_events = 0;
        };
#else
        auto ep_sync = [](Conn&, uint32_t) {};
        auto ep_del = [](Conn&) {};
        (void)ep_sync;
#endif

        auto close_conn_sock = [&](Conn& c) {
            ep_del(c);
            if (c.fd != kInvalidSock) {
                close_sock(c.fd);
                c.fd = kInvalidSock;
                active_connections.fetch_sub(1, std::memory_order_relaxed);
            }
        };

        auto flush_carry = [&](Conn& c) -> bool {
            c.carry_started_at = {};
            if (c.partial_slab) {
                const auto size = c.partial_size;
                c.partial_size = 0;
                return submit_slab_write(c, std::move(c.partial_slab), size);
            }
            if (c.carry.empty()) return true;
            const bool ok = submit_copy_write(c, c.carry.data(), c.carry.size());
            c.carry.clear();
            c.carry.shrink_to_fit();
            return ok;
        };

        auto open_conn = [&](std::unique_ptr<Conn>& c, uint32_t effective_ceiling) -> bool {
            if (!c->fresh_connect) {
                SockFd warm = kInvalidSock;
                {
                    std::lock_guard lk(ka_mu);
                    if (!shared_keepalive.empty()) {
                        warm = shared_keepalive.back();
                        shared_keepalive.pop_back();
                    }
                }
                if (warm != kInvalidSock) {
                    c->fd = warm;
                    c->reused_conn = true;
                    c->state = Conn::State::SENDING;
                    c->connect_done_at = Clock::now();
                    return true;
                }
            }
            ResolvedAddr addr{};
            uint32_t fail_err = TD_ERROR_NONE;
            std::string fail_msg;
            if (!ensure_resolved(addr, fail_err, fail_msg)) {
                if (fail_err == TD_ERROR_POLICY) {
                    set_terminal(FastHttpOutcome::FAILED, fail_err, std::move(fail_msg));
                }
                return false;
            }
            SockFd s = ::socket(addr.family, addr.socktype, addr.protocol);
            if (s == kInvalidSock) return false;
            if (!set_nonblocking(s)) { close_sock(s); return false; }
            configure_socket(s, effective_ceiling);
            const int rc = ::connect(s, reinterpret_cast<const sockaddr*>(&addr.storage), addr.length);
            if (rc == 0) {
                c->fd = s;
                c->state = Conn::State::SENDING;
                c->connect_done_at = Clock::now();
            } else if (sock_in_progress()) {
                c->fd = s;
                c->state = Conn::State::CONNECTING;
            } else {
                close_sock(s);
                return false;
            }
            new_connections.fetch_add(1, std::memory_order_relaxed);
            const uint32_t ac = active_connections.fetch_add(1, std::memory_order_relaxed) + 1;
            uint32_t pk = peak_connections.load(std::memory_order_relaxed);
            while (ac > pk && !peak_connections.compare_exchange_weak(pk, ac, std::memory_order_relaxed)) {}
            return true;
        };

        auto try_send_req = [&](Conn& c) -> int {
            while (c.req_sent < c.req_buf.size()) {
#ifdef MSG_NOSIGNAL
                const auto sent = ::send(c.fd, c.req_buf.data() + c.req_sent, static_cast<int>(c.req_buf.size() - c.req_sent), MSG_NOSIGNAL);
#else
                const auto sent = ::send(c.fd, c.req_buf.data() + c.req_sent, static_cast<int>(c.req_buf.size() - c.req_sent), 0);
#endif
                if (sent > 0) {
                    c.req_sent += static_cast<size_t>(sent);
                    c.last_io_at = Clock::now();
                } else if (sent < 0 && sock_would_block()) {
                    return 0;
                } else {
                    return -1;
                }
            }
            c.state = Conn::State::HEADERS;
            c.hdr_buf.clear();
            return 1;
        };

        auto push_conn = [&](std::unique_ptr<Conn> c) {
            c->shard_slot = conns.size();
            conns.push_back(std::move(c));
        };
        auto erase_conn_at = [&](size_t idx) {
            if (idx + 1 < conns.size()) {
                conns[idx] = std::move(conns.back());
                conns[idx]->shard_slot = idx;
            }
            conns.pop_back();
        };

        // Poll between batches of new TCP handshakes so already-readable
        // sockets can finish and be reused before opening hundreds more.
        // A slow source can still reach the configured ceiling.
        bool refill_pending = false;
#ifdef _WIN32
        Clock::time_point next_dial{};
#endif
        auto spawn_work = [&]() {
#ifdef _WIN32
            // WSAPoll can return immediately on writable sockets. Pace cold
            // batches independently while continuing to drain live sockets.
            if (Clock::now() < next_dial) return;
#endif
            refill_pending = false;
            unsigned cold = 0;
            while (!should_stop()) {
                Range r{};
                bool fresh = false;
                std::shared_ptr<ActiveRecord> rec;
                uint64_t lease = 0;
                uint32_t cur_ceiling = 1;
                bool all_done = false;
                if (!acquire_work(shard_idx, conns.size(), r, fresh, rec, lease, cur_ceiling, all_done)) {
                    if (all_done) {
                        set_terminal(FastHttpOutcome::COMPLETED, TD_ERROR_NONE, "");
                    }
                    break;
                }
                if (cur_ceiling >= 32) ensure_shards_for(cur_ceiling);
                auto c = std::make_unique<Conn>();
                c->assigned = r;
                c->cursor = r.begin;
                c->open_ended = (r.end == kMaxOffset);
                c->fresh_connect = fresh;
                c->lease_id = lease;
                c->active = std::move(rec);
                c->started_at = Clock::now();
                c->last_io_at = c->started_at;
                c->req_buf = build_request(r);
                if (!open_conn(c, cur_ceiling)) {
                    release_active(c->active, c->lease_id, false, true, false, 0, c->assigned.begin, c->cursor, c->assigned.end, c->started_at, c->first_byte_at, true);
                    break;
                }
                if (c->state == Conn::State::SENDING) {
                    const int sr = try_send_req(*c);
                    if (sr < 0) {
                        const bool reused = c->reused_conn;
                        close_conn_sock(*c);
                        release_active(c->active, c->lease_id, false, true, reused, 0, c->assigned.begin, c->cursor, c->assigned.end, c->started_at, c->first_byte_at, true);
                        continue;
                    }
                }
                if (!c->reused_conn) ++cold;
                push_conn(std::move(c));
#ifdef _WIN32
                const unsigned batch = cur_ceiling <= 64 ? 2u : 16u;
#else
                constexpr unsigned batch = 8;
#endif
                if (cur_ceiling >= 32 && cold >= batch) {
#ifdef _WIN32
                    next_dial = Clock::now() + std::chrono::milliseconds(cur_ceiling <= 64 ? 5 : 1);
#endif
                    refill_pending = true;
                    break;
                }
            }
        };

        // Drain body bytes directly into a pooled zero-copy slab and hand off to single async writer thread.
        auto drain_body = [&](Conn& c) -> int {
            const bool single_conn = (active_shard_count.load(std::memory_order_relaxed) == 1 && conns.size() == 1);
            size_t total_drained_this_turn = 0;
            const size_t turn_limit = single_conn ? (2 * 1024 * 1024) : block_cap;

            while (total_drained_this_turn < turn_limit && !should_stop()) {
                const uint64_t effective_end = c.active->end.load(std::memory_order_acquire);
                if (c.cursor + c.buffered() >= effective_end) {
                    if (!flush_carry(c)) return -2;
                    return 1;
                }
                uint64_t remaining = effective_end - c.cursor - c.buffered();
                if (c.has_content_length) {
                    const uint64_t cl_rem = c.expected_body_len > (c.body_bytes + c.buffered())
                        ? (c.expected_body_len - (c.body_bytes + c.buffered()))
                        : 0;
                    if (cl_rem == 0) {
                        if (!flush_carry(c)) return -2;
                        return 1;
                    }
                    remaining = std::min(remaining, cl_rem);
                }

                size_t max_read = std::min<uint64_t>(remaining, block_cap - c.buffered());
                const bool paced_read = is_speed_limited();
                if (paced_read) {
                    // Both token buckets can have a capacity of only 16 KiB.
                    const size_t paced = std::min<size_t>(max_read, 16384);
                    if (!reserve_speed(paced)) {
                        c.throttled_until = Clock::now() + std::chrono::milliseconds(5);
                        return 0;
                    }
                    max_read = paced;
                }

                auto slab = c.partial_slab ? std::move(c.partial_slab) : acquire_slab_blocking();
                if (!slab) return -2;

                size_t filled = c.partial_size;
                c.partial_size = 0;
                if (!c.carry.empty()) {
                    filled = c.carry.size();
                    std::memcpy(slab.get(), c.carry.data(), filled);
                    c.carry.clear();
                }

                bool hit_eagain = false;
                bool hit_eof = false;
                bool hit_err = false;
                while (filled < block_cap && remaining > 0) {
                    size_t want = static_cast<size_t>(std::min<uint64_t>(remaining, block_cap - filled));
                    if (paced_read) want = std::min(want, max_read);
                    if (want == 0) break;
                    const auto n = ::recv(c.fd, slab.get() + filled, static_cast<int>(want), 0);
                    if (n > 0) {
                        const auto got = static_cast<size_t>(n);
                        filled += got;
                        remaining -= got;
                        total_drained_this_turn += got;
                        if (paced_read) break;
                    } else if (n == 0) {
                        hit_eof = true;
                        break;
                    } else if (sock_would_block()) {
                        hit_eagain = true;
                        break;
                    } else {
                        hit_err = true;
                        break;
                    }
                }

                const auto now = Clock::now();
                const uint64_t cur_end = c.active->end.load(std::memory_order_acquire);
                const uint64_t max_accept = cur_end > c.cursor ? (cur_end - c.cursor) : 0;
                if (filled > max_accept) {
                    filled = static_cast<size_t>(max_accept);
                    c.forbid_reuse = true;
                }

                const bool at_end = (c.cursor + filled >= cur_end) ||
                                    (c.has_content_length && (c.body_bytes + filled) >= c.expected_body_len) ||
                                    (hit_eof && c.open_ended && !c.has_content_length);

                if (filled > 0) {
                    const bool carry_old = c.carry_started_at != Clock::time_point{} && (now - c.carry_started_at) >= std::chrono::milliseconds(150);
                    const size_t flush_at = retain_partial ? block_cap : min_direct_flush;
                    if (filled >= flush_at || at_end || hit_eof || hit_err || carry_old || paced_read) {
                        if (!submit_slab_write(c, std::move(slab), filled)) return -2;
                        c.carry_started_at = {};
                        update_conn_rate(c, now);
                    } else {
                        if (retain_partial) {
                            c.partial_slab = std::move(slab);
                            c.partial_size = filled;
                        } else {
                            c.carry.assign(slab.get(), slab.get() + filled);
                            return_slab(std::move(slab));
                        }
                        if (c.carry_started_at == Clock::time_point{}) c.carry_started_at = now;
                        update_conn_rate(c, now);
                    }
                } else {
                    return_slab(std::move(slab));
                }

                if (at_end) return 1;
                if (hit_err || hit_eof) return -1;
                if (hit_eagain) return 0;
            }
            return 0;
        };

        auto finish_conn = [&](std::unique_ptr<Conn>& c, bool ok, bool net_err, bool reschedule = false) {
            if (c->partial_slab) return_slab(std::move(c->partial_slab));
            const bool can_reuse = ok && c->keep_alive && !c->forbid_reuse &&
                                   !c->active->tail_cut.load(std::memory_order_relaxed) &&
                                   c->has_content_length && c->body_bytes == c->expected_body_len;
            if (can_reuse && c->fd != kInvalidSock && !should_stop()) {
                ep_del(*c);
                {
                    std::lock_guard lk(ka_mu);
                    shared_keepalive.push_back(c->fd);
                }
                c->fd = kInvalidSock;
            } else {
                close_conn_sock(*c);
            }
            const uint64_t eff_end = c->active ? c->active->end.load(std::memory_order_acquire) : c->assigned.end;
            release_active(c->active, c->lease_id, ok, net_err, c->reused_conn, c->body_bytes,
                           c->assigned.begin, c->cursor, eff_end, c->started_at, c->first_byte_at,
                           c->forbid_reuse, reschedule);
        };

        auto handle_conn_io = [&](std::unique_ptr<Conn>& c, bool readable, bool writable, bool err_ev) -> bool {
            if (err_ev && c->state != Conn::State::BODY) {
                finish_conn(c, false, true);
                return false;
            }
            if (c->state == Conn::State::CONNECTING && (writable || err_ev)) {
                int so_err = 0;
                socklen_t len = sizeof(so_err);
                if (::getsockopt(c->fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &len) != 0 || so_err != 0) {
                    finish_conn(c, false, true);
                    return false;
                }
                c->connect_done_at = Clock::now();
                const auto conn_us = static_cast<uint64_t>(std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::microseconds>(c->connect_done_at - c->started_at).count()));
                connect_us_sum.fetch_add(conn_us, std::memory_order_relaxed);
                c->state = Conn::State::SENDING;
                writable = true;
            }
            if (c->state == Conn::State::SENDING && writable) {
                const int sr = try_send_req(*c);
                if (sr < 0) { finish_conn(c, false, true); return false; }
                if (sr == 0) return true;
                readable = true;
            }
            if (c->state == Conn::State::HEADERS && readable) {
                char hbuf[4096];
                while (c->state == Conn::State::HEADERS) {
                    const auto n = ::recv(c->fd, hbuf, sizeof(hbuf), 0);
                    if (n > 0) {
                        const auto recv_now = Clock::now();
                        c->last_io_at = recv_now;
                        c->hdr_buf.append(hbuf, static_cast<size_t>(n));
                        const auto sep = c->hdr_buf.find("\r\n\r\n");
                        if (sep != std::string::npos) {
                            const size_t hdr_total = sep + 4;
                            const int pr = process_response_headers(*c, c->hdr_buf.data(), hdr_total);
                            if (pr == 1) {
                                close_conn_sock(*c);
                                release_active(c->active, c->lease_id, false, false, c->reused_conn, 0, c->assigned.begin, c->cursor, c->assigned.end, c->started_at, c->first_byte_at, true);
                                set_terminal(FastHttpOutcome::FALLBACK_TO_CURL, TD_ERROR_NONE, "");
                                return false;
                            }
                            if (pr == 2) {
                                close_conn_sock(*c);
                                release_active(c->active, c->lease_id, false, false, c->reused_conn, 0, c->assigned.begin, c->cursor, c->assigned.end, c->started_at, c->first_byte_at, true);
                                return false;
                            }
                            if (pr == 3) {
                                finish_conn(c, true, false);
                                return false;
                            }
                            c->state = Conn::State::BODY;
                            const size_t extra = c->hdr_buf.size() - hdr_total;
                            if (extra > 0) {
                                const uint64_t cur_end = c->active->end.load(std::memory_order_acquire);
                                const uint64_t max_accept = cur_end > c->cursor ? (cur_end - c->cursor) : 0;
                                size_t take = static_cast<size_t>(std::min<uint64_t>(extra, max_accept));
                                if (c->has_content_length) take = static_cast<size_t>(std::min<uint64_t>(take, c->expected_body_len));
                                if (extra > take) c->forbid_reuse = true;
                                if (take > 0) {
                                    const char* bp = c->hdr_buf.data() + hdr_total;
                                    const bool done_now = (c->cursor + take >= cur_end) || (c->has_content_length && take >= c->expected_body_len);
                                    if (take >= min_direct_flush || done_now) {
                                        if (!submit_copy_write(*c, bp, take)) {
                                            close_conn_sock(*c);
                                            release_active(c->active, c->lease_id, false, false, c->reused_conn, c->body_bytes, c->assigned.begin, c->cursor, c->assigned.end, c->started_at, c->first_byte_at, true);
                                            return false;
                                        }
                                        update_conn_rate(*c, recv_now);
                                    } else {
                                        c->carry.assign(bp, bp + take);
                                        c->carry_started_at = recv_now;
                                        update_conn_rate(*c, recv_now);
                                    }
                                    if (done_now) {
                                        c->hdr_buf.clear();
                                        c->hdr_buf.shrink_to_fit();
                                        finish_conn(c, true, false);
                                        return false;
                                    }
                                }
                            }
                            c->hdr_buf.clear();
                            c->hdr_buf.shrink_to_fit();
                            break;
                        }
                        if (c->hdr_buf.size() > kMaxHeaderBytes) {
                            set_terminal(FastHttpOutcome::FAILED, TD_ERROR_HTTP, "Response headers exceed limit");
                            close_conn_sock(*c);
                            release_active(c->active, c->lease_id, false, false, c->reused_conn, 0, c->assigned.begin, c->cursor, c->assigned.end, c->started_at, c->first_byte_at, true);
                            return false;
                        }
                    } else if (n == 0) {
                        finish_conn(c, false, true);
                        return false;
                    } else if (sock_would_block()) {
                        return true;
                    } else {
                        finish_conn(c, false, true);
                        return false;
                    }
                }
            }
            if (c->state == Conn::State::BODY && (readable || err_ev)) {
                const int dr = drain_body(*c);
                if (dr == 1) { finish_conn(c, true, false); return false; }
                if (dr == -1) { finish_conn(c, false, true); return false; }
                if (dr == -2) {
                    close_conn_sock(*c);
                    release_active(c->active, c->lease_id, false, false, c->reused_conn, c->body_bytes, c->assigned.begin, c->cursor, c->assigned.end, c->started_at, c->first_byte_at, true);
                    return false;
                }
            }
            return true;
        };

        while (!should_stop()) {
            const uint64_t cur_epoch = cfg.network_epoch ? cfg.network_epoch->load(std::memory_order_relaxed) : 0;
            if (cur_epoch != last_epoch) {
                last_epoch = cur_epoch;
                {
                    std::lock_guard lk(mu);
                    source_speed = {};
                    adaptive = {};
                    adaptive_cached_ceiling = 0;
#ifdef _WIN32
                    short_startup = false;
#endif
                }
                {
                    std::lock_guard lk(ka_mu);
                    while (!shared_keepalive.empty()) {
                        close_sock(shared_keepalive.front());
                        shared_keepalive.pop_front();
                        active_connections.fetch_sub(1, std::memory_order_relaxed);
                    }
                }
                for (size_t index = 0; index < conns.size();) {
                    auto& c = conns[index];
                    const bool probing = c->state != Conn::State::BODY && !c->body_bytes;
                    if (!probing) {
                        std::lock_guard lk(mu);
                        if (whole_file || !range_supported || (etag.empty() && cfg.expected_sha256.empty())) {
                            c->forbid_reuse = true;
                            ++index;
                            continue;
                        }
                    }
                    if (!flush_carry(*c)) break;
                    c->forbid_reuse = true;
                    {
                        std::lock_guard lk(mu);
                        fresh_connect_offsets.insert(c->cursor);
                        auto retry = range_retries.find(c->assigned.begin);
                        if (retry != range_retries.end() && c->cursor != c->assigned.begin) {
                            const auto previous = retry->second;
                            range_retries.erase(retry);
                            if (c->cursor < c->active->end.load(std::memory_order_relaxed))
                                range_retries.emplace(c->cursor, previous);
                        }
                    }
                    finish_conn(c, false, false);
                    erase_conn_at(index);
                }
            }

            const uint64_t epoch_before_spawn = work_epoch.load(std::memory_order_acquire);
            (void)epoch_before_spawn;
            spawn_work();
            if (should_stop()) break;

            const auto now = Clock::now();
            bool sampled_waiters = false, recover_waiters = false;
            const int64_t all_stalled_ms = cfg.read_ms >= 6000
                ? static_cast<int64_t>(std::clamp<uint32_t>(cfg.read_ms / 2, 4000u, 10000u))
                : 0;
            for (size_t i = 0; i < conns.size();) {
                auto& c = conns[i];
                const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - c->last_io_at).count();
                const uint32_t limit_ms = (c->state == Conn::State::CONNECTING) ? cfg.connect_ms : cfg.read_ms;
                bool peer_stalled = false;
                bool slow_recycle = false;
                if (elapsed_ms >= 2500 && c->first_byte_at == Clock::time_point{} &&
                    (c->state == Conn::State::HEADERS || c->state == Conn::State::BODY) &&
                    range_supported && cfg.retry_count > 0 && !is_speed_limited()) {
                    std::lock_guard lk(mu);
                    if (now >= next_silent_batch) {
                        next_silent_batch = now + std::chrono::milliseconds(125);
                        silent_probes = 4;
                    }
                    if (!sampled_waiters) {
                        sampled_waiters = true;
                        size_t waiting = 0;
                        for (const auto& active : active_records) {
                            if (active->first_byte_at.load(std::memory_order_relaxed) == Clock::time_point{}) ++waiting;
                        }
                        recover_waiters = waiting <= std::max<size_t>(2, active_records.size() / 64) ||
                            (total > 0 && coverage.bytes() >= static_cast<uint64_t>(total - total / 4)
                             && waiting == active_records.size());
                    }
                    peer_stalled = silent_probes && recover_waiters && !range_retries.contains(c->assigned.begin) &&
                        source_speed.stalled_start(c->last_io_at, now,
                                                   std::min(cfg.connections, cfg.host_limit));
                    if (peer_stalled) --silent_probes;
                } else if (c->state == Conn::State::BODY && range_supported && cfg.retry_count > 0 && !is_speed_limited() &&
                           elapsed_ms >= 2000 && c->first_byte_at != Clock::time_point{}) {
                    std::lock_guard lk(mu);
                    const bool slow_paced = source_speed.bytes_per_second > 0.0 && source_speed.bytes_per_second < 64.0 * 1024.0;
                    const int64_t peer_lim = slow_paced ? 5000 : 2000;
                    if (elapsed_ms >= peer_lim &&
                        (source_speed.last_completed_at > c->last_io_at ||
                         (source_speed.last_completed_at != Clock::time_point{} && elapsed_ms >= peer_lim + 500))) {
                        peer_stalled = true;
                    } else if (elapsed_ms >= std::max<int64_t>(peer_lim, 4000)) {
                        for (const auto& other : active_records) {
                            const auto last = other->last_body_at.load(std::memory_order_relaxed);
                            if (other.get() == c->active.get() || last == Clock::time_point{}) continue;
                            if (last > c->last_io_at && (now - last) < std::chrono::seconds(2)) {
                                peer_stalled = true;
                                break;
                            }
                        }
                    }
                    if (!peer_stalled && all_stalled_ms > 0 && elapsed_ms >= all_stalled_ms && !active_records.empty()) {
                        bool all_idle = true;
                        for (const auto& a : active_records) {
                            const auto last = a->last_body_at.load(std::memory_order_relaxed);
                            const auto ref_t = last != Clock::time_point{} ? last : a->started_at;
                            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - ref_t).count() < all_stalled_ms) {
                                all_idle = false;
                                break;
                            }
                        }
                        if (all_idle) peer_stalled = true;
                    }
                } else if (cfg.tail_assist && c->state == Conn::State::BODY && range_supported && !is_speed_limited() &&
                           c->first_byte_at != Clock::time_point{} && c->body_bytes >= 98304 &&
                           !c->active->tail_cut.load(std::memory_order_relaxed)) {
                    const double age = std::chrono::duration<double>(now - c->first_byte_at).count();
                    if (age >= 1.25 && c->bps > 0.0) {
                        std::lock_guard lk(mu);
                        const uint32_t recycle_budget = std::clamp<uint32_t>(
                            std::min(cfg.connections, cfg.host_limit) / 4u, 1u, 8u);
                        if (throughput_recycles < recycle_budget && active_records.size() <= 64 && !range_retries.contains(c->assigned.begin)) {
                            double peer_speed = source_speed.fresh(now) ? source_speed.bytes_per_second : 0.0;
                            for (const auto& other : active_records) {
                                if (other.get() == c->active.get()) continue;
                                const auto last = other->last_body_at.load(std::memory_order_relaxed);
                                if (last == Clock::time_point{} || now - last >= std::chrono::seconds(1)) continue;
                                if (other->body_bytes.load(std::memory_order_relaxed) < 65536) continue;
                                peer_speed = std::max(peer_speed, other->bps.load(std::memory_order_relaxed));
                            }
                            const auto range_end = c->active->end.load(std::memory_order_relaxed);
                            if (peer_speed >= c->bps * 2.75 && c->cursor < range_end) {
                                const double remaining = static_cast<double>(range_end - c->cursor);
                                const double eta = remaining / c->bps;
                                const double startup = source_speed.fresh(now)
                                    ? std::clamp(source_speed.startup_seconds, 0.01, 0.5) : 0.2;
                                const double recycled_eta = startup + remaining / peer_speed;
                                if (eta >= 1.5 && eta - recycled_eta >= std::max(0.35, startup)) {
                                    ++throughput_recycles;
                                    slow_recycle = true;
                                }
                            }
                        }
                    }
                }
                if (elapsed_ms >= static_cast<int64_t>(limit_ms) || peer_stalled || slow_recycle) {
                    (void)flush_carry(*c);
                    c->forbid_reuse = true;
                    finish_conn(c, false, !slow_recycle, slow_recycle);
                    erase_conn_at(i);
                    continue;
                }
                if (c->buffered() != 0 && c->carry_started_at != Clock::time_point{} &&
                    now - c->carry_started_at >= std::chrono::milliseconds(150)) {
                    if (!flush_carry(*c)) {
                        close_conn_sock(*c);
                        release_active(c->active, c->lease_id, false, false, c->reused_conn, c->body_bytes, c->assigned.begin, c->cursor, c->assigned.end, c->started_at, c->first_byte_at, true);
                        erase_conn_at(i);
                        continue;
                    }
                }
                ++i;
            }
            if (should_stop()) break;

            int wait_ms = refill_pending ? 1 : (is_speed_limited() ? 5 : 25);

#ifdef __linux__
            if (epfd >= 0) {
                for (auto& c : conns) {
                    uint32_t want = EPOLLRDHUP;
                    if (c->state == Conn::State::CONNECTING || c->state == Conn::State::SENDING) {
                        want |= EPOLLOUT;
                    } else if (c->throttled_until <= now) {
                        want |= EPOLLIN;
                    } else {
                        wait_ms = std::min(wait_ms, 5);
                    }
                    ep_sync(*c, want);
                }
                std::array<epoll_event, 128> evs{};
                const int nfds = ::epoll_wait(epfd, evs.data(), static_cast<int>(evs.size()), wait_ms);
                if (nfds > 0) {
                    for (int k = 0; k < nfds; ++k) {
                        if (!evs[k].data.ptr) {
                            wakes[shard_idx]->drain();
                            continue;
                        }
                        auto* raw = static_cast<Conn*>(evs[k].data.ptr);
                        const size_t slot = raw->shard_slot;
                        if (slot >= conns.size() || conns[slot].get() != raw) continue;
                        const bool rd = (evs[k].events & (EPOLLIN | EPOLLRDHUP | EPOLLHUP)) != 0;
                        const bool wr = (evs[k].events & EPOLLOUT) != 0;
                        const bool er = (evs[k].events & (EPOLLERR | EPOLLHUP)) != 0;
                        if (!handle_conn_io(conns[slot], rd, wr, er)) {
                            erase_conn_at(slot);
                        }
                        if (should_stop()) break;
                    }
                }
            }
#elif defined(_WIN32)
            if (conns.empty()) {
                std::unique_lock lk(shard_cv_mu);
                shard_cv.wait_for(lk, std::chrono::milliseconds(20), [&] {
                    return should_stop() || work_epoch.load(std::memory_order_acquire) != epoch_before_spawn;
                });
            } else {
                pfds.clear();
                pfds.reserve(conns.size());
                map_c.clear();
                map_c.reserve(conns.size());
                for (auto& c : conns) {
                    if (c->fd == kInvalidSock) continue;
                    WSAPOLLFD p{};
                    p.fd = c->fd;
                    if (c->state == Conn::State::CONNECTING || c->state == Conn::State::SENDING) {
                        p.events = POLLWRNORM;
                    } else if (c->throttled_until <= now) {
                        p.events = POLLRDNORM;
                    } else {
                        wait_ms = std::min(wait_ms, 5);
                        continue;
                    }
                    pfds.push_back(p);
                    map_c.push_back(c.get());
                }
                if (pfds.empty()) {
                    std::unique_lock lk(shard_cv_mu);
                    shard_cv.wait_for(lk, std::chrono::milliseconds(5), [&] { return should_stop(); });
                } else {
                    const int rc = ::WSAPoll(pfds.data(), static_cast<ULONG>(pfds.size()), wait_ms);
                    if (rc > 0) {
                        for (size_t k = 0; k < pfds.size(); ++k) {
                            const auto rev = pfds[k].revents;
                            if (!rev) continue;
                            auto* raw = map_c[k];
                            const size_t slot = raw->shard_slot;
                            if (slot >= conns.size() || conns[slot].get() != raw) continue;
                            const bool rd = (rev & (POLLRDNORM | POLLHUP)) != 0;
                            const bool wr = (rev & POLLWRNORM) != 0;
                            const bool er = (rev & (POLLERR | POLLHUP | POLLNVAL)) != 0;
                            if (!handle_conn_io(conns[slot], rd, wr, er)) {
                                erase_conn_at(slot);
                            }
                            if (should_stop()) break;
                        }
                    }
                }
            }
#else
            pfds.clear();
            pfds.reserve(conns.size() + 1);
            map_c.clear();
            map_c.reserve(conns.size() + 1);
            if (wakes[shard_idx]->pipe_r >= 0) {
                pfds.push_back(pollfd{wakes[shard_idx]->pipe_r, POLLIN, 0});
                map_c.push_back(nullptr);
            }
            for (auto& c : conns) {
                if (c->fd == kInvalidSock) continue;
                short ev = 0;
                if (c->state == Conn::State::CONNECTING || c->state == Conn::State::SENDING) ev = POLLOUT;
                else if (c->throttled_until <= now) ev = POLLIN;
                else { wait_ms = std::min(wait_ms, 5); continue; }
                pfds.push_back(pollfd{c->fd, ev, 0});
                map_c.push_back(c.get());
            }
            const int rc = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), wait_ms);
            if (rc > 0) {
                for (size_t k = 0; k < pfds.size(); ++k) {
                    const auto rev = pfds[k].revents;
                    if (!rev) continue;
                    if (!map_c[k]) { wakes[shard_idx]->drain(); continue; }
                    auto* raw = map_c[k];
                    const size_t slot = raw->shard_slot;
                    if (slot >= conns.size() || conns[slot].get() != raw) continue;
                    const bool rd = (rev & (POLLIN | POLLHUP)) != 0;
                    const bool wr = (rev & POLLOUT) != 0;
                    const bool er = (rev & (POLLERR | POLLHUP | POLLNVAL)) != 0;
                    if (!handle_conn_io(conns[slot], rd, wr, er)) {
                        erase_conn_at(slot);
                    }
                    if (should_stop()) break;
                }
            }
#endif
        }

        for (auto& c : conns) {
            if (c->buffered() != 0) (void)flush_carry(*c);
            close_conn_sock(*c);
            if (c->lease_id) process_resources().release(c->lease_id);
            active_requests.fetch_sub(1, std::memory_order_relaxed);
            std::lock_guard lk(mu);
            std::erase_if(active_records, [&](const auto& a) { return a.get() == c->active.get(); });
        }
        conns.clear();
#ifdef __linux__
        if (epfd >= 0) ::close(epfd);
#endif
    }

    FastHttpProgress snapshot_progress() const {
        FastHttpProgress p{};
        p.downloaded_bytes = downloaded_bytes.load(std::memory_order_relaxed);
        p.durable_bytes = durable_bytes.load(std::memory_order_relaxed);
        p.wire_bytes = wire_bytes.load(std::memory_order_relaxed);
        p.total_bytes = total_bytes.load(std::memory_order_relaxed);
        p.request_count = request_count.load(std::memory_order_relaxed);
        p.active_requests = active_requests.load(std::memory_order_relaxed);
        p.peak_active_requests = peak_active_requests.load(std::memory_order_relaxed);
        p.http_status = http_status.load(std::memory_order_relaxed);
        p.finished_requests = finished_requests.load(std::memory_order_relaxed);
        p.new_connections = new_connections.load(std::memory_order_relaxed);
        p.dns_us_sum = dns_us_sum.load(std::memory_order_relaxed);
        p.connect_us_sum = connect_us_sum.load(std::memory_order_relaxed);
        p.first_byte_us_sum = first_byte_us_sum.load(std::memory_order_relaxed);
        p.task_first_byte_us = task_first_byte_us.load(std::memory_order_relaxed);
        p.active_connections = active_connections.load(std::memory_order_relaxed);
        p.peak_connections = peak_connections.load(std::memory_order_relaxed);
        p.transfer_started = transfer_started.load(std::memory_order_acquire);
        {
            std::lock_guard lk(const_cast<std::mutex&>(mu));
            p.tail_handoffs = tail_handoffs;
            p.range_bytes = last_range_bytes;
            p.concurrency_target = last_concurrency_target;
            p.identity = cfg.expected_sha256.empty() ? (etag.empty() ? TD_UNVERIFIED : TD_VALIDATOR) : TD_EXPECTED_SHA256;
        }
        return p;
    }
};

FastHttpSession::FastHttpSession(FastHttpConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

FastHttpSession::~FastHttpSession() = default;

void FastHttpSession::wake() noexcept {
    if (impl_) impl_->wake_all();
}

bool FastHttpSession::finished() const noexcept {
    if (!impl_) return true;
    const auto out = static_cast<FastHttpOutcome>(impl_->outcome.load(std::memory_order_acquire));
    return out != FastHttpOutcome::RUNNING || impl_->alive_workers.load(std::memory_order_acquire) == 0;
}

FastHttpProgress FastHttpSession::poll_progress() const {
    if (!impl_) return {};
    return impl_->snapshot_progress();
}

FastHttpResult FastHttpSession::finish_and_collect() {
    FastHttpResult res{};
    if (!impl_) return res;
    impl_->stop_and_join();

    auto out = static_cast<FastHttpOutcome>(impl_->outcome.load(std::memory_order_acquire));
    if (out == FastHttpOutcome::RUNNING) out = FastHttpOutcome::PAUSED_OR_CANCELLED;
    res.outcome = out;
    res.error_code = impl_->error_code;
    res.error_message = std::move(impl_->error_message);
    res.fallback_http_status = impl_->fallback_http_status;
    res.fallback_retry_ms = impl_->fallback_retry_ms;
    res.coverage = std::move(impl_->coverage);
    res.pending_blocks = std::move(impl_->uncommitted_blocks);
    res.etag = std::move(impl_->etag);
    res.validator_origin = std::move(impl_->validator_origin);
    res.total = impl_->total;
    res.whole_file = impl_->whole_file;
    res.identity_checked = impl_->identity_checked;
    res.range_supported = impl_->range_supported;
    res.session_range_allowed = impl_->session_range_allowed;
    res.disk_space_checked = impl_->disk_space_checked;
    res.preallocated = impl_->preallocated;
    res.durable_bytes = impl_->durable_bytes.load(std::memory_order_relaxed);
    // Finalize once, after both the writer and all network workers have joined.
    if (out == FastHttpOutcome::COMPLETED && impl_->stream_hash_valid && impl_->stream_hash &&
        res.total >= 0 && impl_->stream_hash_offset == static_cast<uint64_t>(res.total)) {
        res.stream_sha256 = impl_->stream_hash->finish();
        res.stream_sha256_valid = !res.stream_sha256.empty();
    }
    res.progress = impl_->snapshot_progress();
    return res;
}

} // namespace td
