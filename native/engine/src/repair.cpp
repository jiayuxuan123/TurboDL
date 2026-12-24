#include <turbodl/engine.h>
#include "storage.hpp"
#include <curl/curl.h>
#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#endif

namespace {
constexpr uint64_t kSampleBytes = 4096;
constexpr size_t kScanChunk = 64 * 1024;
constexpr size_t kWriteBufBytes = 512 * 1024;
constexpr int kMaxRedirects = 10;

template <size_t N>
void set_text(char (&dst)[N], std::string_view value) {
    const auto n = std::min(N - 1, value.size());
    std::memcpy(dst, value.data(), n);
    dst[n] = 0;
}

std::string to_lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim_str(std::string s) {
    const auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

std::string url_part(const std::string& url, CURLUPart part) {
    auto* u = curl_url();
    if (!u) throw std::bad_alloc();
    char* p = nullptr;
    std::string out;
    if (curl_url_set(u, CURLUPART_URL, url.c_str(), 0) == CURLUE_OK &&
        curl_url_get(u, part, &p, CURLU_DEFAULT_PORT) == CURLUE_OK && p) {
        out = p;
    }
    curl_free(p);
    curl_url_cleanup(u);
    return out;
}

std::string resolve_redirect(const std::string& base, const std::string& loc) {
    auto* u = curl_url();
    if (!u) throw std::bad_alloc();
    char* p = nullptr;
    std::string out;
    if (curl_url_set(u, CURLUPART_URL, base.c_str(), 0) == CURLUE_OK &&
        curl_url_set(u, CURLUPART_URL, loc.c_str(), 0) == CURLUE_OK &&
        curl_url_get(u, CURLUPART_URL, &p, 0) == CURLUE_OK && p) {
        out = p;
    }
    curl_free(p);
    curl_url_cleanup(u);
    return out;
}

bool is_http_url(const std::string& url) {
    auto s = to_lower(url_part(url, CURLUPART_SCHEME));
    return (s == "http" || s == "https") && !url_part(url, CURLUPART_HOST).empty();
}

bool public_v4(uint32_t ip) {
    return (ip >> 24) != 0 && (ip >> 24) != 10 && (ip >> 24) != 127 &&
           (ip >> 16) != 0xa9fe && (ip >> 20) != 0xac1 && (ip >> 16) != 0xc0a8 &&
           (ip >> 22) != 0x191 && (ip >> 28) < 14;
}

bool public_v6(const unsigned char* b, bool allow_loopback) {
    bool zero = std::all_of(b, b + 15, [](auto c) { return c == 0; });
    if (zero) return allow_loopback && b[15] == 1;
    if (std::all_of(b, b + 10, [](auto c) { return c == 0; }) && b[10] == 255 && b[11] == 255) {
        uint32_t v = (uint32_t(b[12]) << 24) | (uint32_t(b[13]) << 16) | (uint32_t(b[14]) << 8) | b[15];
        return public_v4(v) || (allow_loopback && (v >> 24) == 127);
    }
    return (b[0] & 0xe0) == 0x20 && !(b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0d && b[3] == 0xb8);
}

bool host_allowed(const std::string& url, bool allow_loopback) {
    auto host = to_lower(url_part(url, CURLUPART_HOST));
    while (!host.empty() && host.back() == '.') host.pop_back();
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
    if (host.empty()) return false;
    if (allow_loopback) return true;
    if (host == "localhost" || host.ends_with(".localhost") || host.ends_with(".local") || host.ends_with(".internal"))
        return false;
    in_addr v4{};
    if (inet_pton(AF_INET, host.c_str(), &v4) == 1) return public_v4(ntohl(v4.s_addr));
    in6_addr v6{};
    if (inet_pton(AF_INET6, host.c_str(), &v6) == 1) return public_v6(v6.s6_addr, false);
    return true;
}

uint16_t sockaddr_port(const curl_sockaddr* a) {
    if (a->family == AF_INET) return ntohs(reinterpret_cast<const sockaddr_in*>(&a->addr)->sin_port);
    if (a->family == AF_INET6) return ntohs(reinterpret_cast<const sockaddr_in6*>(&a->addr)->sin6_port);
    return 0;
}

uint16_t parse_proxy_port(const std::string& proxy) {
    std::string norm = proxy;
    if (norm.find("://") == std::string::npos) norm = "http://" + norm;
    auto ps = url_part(norm, CURLUPART_PORT);
    uint64_t p = 0;
    if (!ps.empty()) {
        auto [e, ec] = std::from_chars(ps.data(), ps.data() + ps.size(), p);
        if (ec == std::errc{} && e == ps.data() + ps.size() && p > 0 && p <= 65535) return static_cast<uint16_t>(p);
    }
    return 1080;
}

struct RepairHttpCtx {
    std::string url;
    std::string proxy;
    std::string ca_bundle;
    std::vector<std::pair<std::string, std::string>> headers;
    uint32_t connect_ms = 15000;
    uint32_t read_ms = 30000;
    bool allow_loopback = false;
    bool insecure_tls = false;
    bool has_proxy = false;
    uint16_t proxy_port = 0;
    bool address_rejected = false;
    std::string content_range;
    std::string location;
    long status = 0;
    std::vector<char>* mem_sink = nullptr;
    FILE* file_sink = nullptr;
    uint64_t file_offset = 0;
    uint64_t expected_len = 0;
    uint64_t written = 0;
    std::vector<char> write_buf;
    bool write_failed = false;
};

curl_socket_t repair_socket_cb(void* user, curlsocktype, curl_sockaddr* address) {
    auto& ctx = *static_cast<RepairHttpCtx*>(user);
    bool ok = false;
    if (ctx.has_proxy) {
        ok = host_allowed(ctx.url, ctx.allow_loopback) &&
             (ctx.proxy_port == 0 || sockaddr_port(address) == ctx.proxy_port);
    } else if (address->family == AF_INET) {
        auto ip = ntohl(reinterpret_cast<sockaddr_in*>(&address->addr)->sin_addr.s_addr);
        ok = public_v4(ip) || (ctx.allow_loopback && (ip >> 24) == 127);
    } else if (address->family == AF_INET6) {
        ok = public_v6(reinterpret_cast<sockaddr_in6*>(&address->addr)->sin6_addr.s6_addr, ctx.allow_loopback);
    }
    if (!ok) {
        ctx.address_rejected = true;
        return CURL_SOCKET_BAD;
    }
    auto sock = ::socket(address->family, address->socktype, address->protocol);
    if (sock != CURL_SOCKET_BAD) {
        int rcvbuf = 2 * 1024 * 1024;
        (void)::setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf), sizeof(rcvbuf));
    }
    return sock;
}

size_t repair_header_cb(char* p, size_t a, size_t b, void* user) {
    auto& ctx = *static_cast<RepairHttpCtx*>(user);
    const size_t n = a * b;
    std::string line(p, n);
    if (line.rfind("HTTP/", 0) == 0) {
        auto sp = line.find(' ');
        if (sp != std::string::npos) {
            ctx.status = std::strtol(line.c_str() + sp + 1, nullptr, 10);
            ctx.content_range.clear();
            ctx.location.clear();
        }
        return n;
    }
    auto colon = line.find(':');
    if (colon != std::string::npos) {
        auto k = to_lower(line.substr(0, colon));
        auto v = trim_str(line.substr(colon + 1));
        if (k == "content-range") ctx.content_range = v;
        else if (k == "location") ctx.location = v;
    }
    return n;
}

size_t repair_write_cb(char* p, size_t a, size_t b, void* user) {
    auto& ctx = *static_cast<RepairHttpCtx*>(user);
    const size_t n = a * b;
    if (ctx.status >= 300 && ctx.status < 400) return n;
    if (ctx.status != 206) return 0;
    if (ctx.mem_sink) {
        if (ctx.mem_sink->size() + n > ctx.expected_len) return 0;
        ctx.mem_sink->insert(ctx.mem_sink->end(), p, p + n);
        ctx.written += n;
        return n;
    }
    if (ctx.file_sink) {
        if (ctx.written + n > ctx.expected_len) return 0;
        try {
            ctx.write_buf.insert(ctx.write_buf.end(), p, p + n);
            if (ctx.write_buf.size() >= kWriteBufBytes) {
                td::write_target_at(ctx.file_sink, ctx.file_offset + ctx.written, ctx.write_buf.data(), ctx.write_buf.size());
                ctx.written += ctx.write_buf.size();
                ctx.write_buf.clear();
            }
            return n;
        } catch (...) {
            ctx.write_failed = true;
            return 0;
        }
    }
    return n;
}

bool parse_content_range(const std::string& cr, uint64_t& start, uint64_t& total) {
    unsigned long long s = 0, e = 0, t = 0;
    int consumed = 0;
    if (std::sscanf(cr.c_str(), "bytes %llu-%llu/%llu%n", &s, &e, &t, &consumed) != 3) return false;
    if (consumed != static_cast<int>(cr.size()) || e < s || e >= t || t == 0) return false;
    start = s;
    total = t;
    return true;
}

CURLcode perform_range_get(RepairHttpCtx& ctx, const std::string& range_spec) {
    std::string cur_url = ctx.url;
    for (int hop = 0; hop <= kMaxRedirects; ++hop) {
        if (!is_http_url(cur_url) || !host_allowed(cur_url, ctx.allow_loopback)) {
            ctx.address_rejected = true;
            return CURLE_COULDNT_CONNECT;
        }
        ctx.url = cur_url;
        ctx.status = 0;
        ctx.content_range.clear();
        ctx.location.clear();
        ctx.address_rejected = false;
        ctx.write_failed = false;

        CURL* easy = curl_easy_init();
        if (!easy) return CURLE_OUT_OF_MEMORY;
        curl_slist* hdrs = nullptr;
        bool has_ua = false;
        for (const auto& [k, v] : ctx.headers) {
            if (to_lower(k) == "user-agent") has_ua = true;
            hdrs = curl_slist_append(hdrs, (k + ": " + v).c_str());
        }
#ifndef TD_ENGINE_VERSION
#define TD_ENGINE_VERSION "0.8.2-beta.2"
#endif
        if (!has_ua) hdrs = curl_slist_append(hdrs, "User-Agent: TurboDL/" TD_ENGINE_VERSION);

        curl_easy_setopt(easy, CURLOPT_URL, cur_url.c_str());
        curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https");
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(easy, CURLOPT_RANGE, range_spec.c_str());
        curl_easy_setopt(easy, CURLOPT_HTTPHEADER, hdrs);
        curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "identity");
        curl_easy_setopt(easy, CURLOPT_HTTP_CONTENT_DECODING, 0L);
        curl_easy_setopt(easy, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
        curl_easy_setopt(easy, CURLOPT_BUFFERSIZE, 524288L);
        curl_easy_setopt(easy, CURLOPT_TCP_NODELAY, 1L);
        curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(ctx.connect_ms));
        curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, static_cast<long>((ctx.read_ms + 999) / 1000));
        curl_easy_setopt(easy, CURLOPT_OPENSOCKETFUNCTION, &repair_socket_cb);
        curl_easy_setopt(easy, CURLOPT_OPENSOCKETDATA, &ctx);
        curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, &repair_header_cb);
        curl_easy_setopt(easy, CURLOPT_HEADERDATA, &ctx);
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, &repair_write_cb);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, &ctx);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, ctx.insecure_tls ? 0L : 1L);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, ctx.insecure_tls ? 0L : 2L);
        if (!ctx.proxy.empty()) curl_easy_setopt(easy, CURLOPT_PROXY, ctx.proxy.c_str());
        if (!ctx.ca_bundle.empty()) curl_easy_setopt(easy, CURLOPT_CAINFO, ctx.ca_bundle.c_str());
#ifdef _WIN32
        curl_easy_setopt(easy, CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_NATIVE_CA));
#endif

        CURLcode rc = curl_easy_perform(easy);
        curl_slist_free_all(hdrs);
        curl_easy_cleanup(easy);

        if (ctx.status >= 300 && ctx.status < 400 && !ctx.location.empty()) {
            auto next = resolve_redirect(cur_url, ctx.location);
            if (to_lower(url_part(cur_url, CURLUPART_SCHEME)) == "https" &&
                to_lower(url_part(next, CURLUPART_SCHEME)) != "https") {
                ctx.address_rejected = true;
                return CURLE_COULDNT_CONNECT;
            }
            cur_url = std::move(next);
            continue;
        }
        return rc;
    }
    return CURLE_TOO_MANY_REDIRECTS;
}

std::vector<char> read_local_slice(FILE* f, uint64_t offset, size_t len) {
    td::seek_target(f, offset);
    std::vector<char> buf(len);
    if (std::fread(buf.data(), 1, len, f) != len) throw std::runtime_error("Local file read failed");
    return buf;
}

uint64_t find_last_nonzero_end(FILE* f, uint64_t limit) {
    std::vector<char> buf(kScanChunk);
    uint64_t pos = limit;
    while (pos > 0) {
        const size_t chunk = static_cast<size_t>(std::min<uint64_t>(buf.size(), pos));
        const uint64_t start = pos - chunk;
        td::seek_target(f, start);
        const size_t got = std::fread(buf.data(), 1, chunk, f);
        if (got != chunk) throw std::runtime_error("Local scan read failed");
        for (size_t i = got; i > 0; --i) {
            if (buf[i - 1] != 0) return start + i;
        }
        pos = start;
    }
    return 0;
}

} // namespace

extern "C" TD_API int32_t td_repair_file(const td_repair_options* o, td_repair_result* out) {
    if (!o || !out || o->struct_size < sizeof(*o) || o->abi_version != TD_ABI_VERSION ||
        out->struct_size < sizeof(*out) || out->abi_version != TD_ABI_VERSION ||
        !o->url || !*o->url || !o->local_path || !*o->local_path ||
        o->header_count > 64 || (o->header_count && !o->headers) ||
        (o->flags & ~TD_TEST_ALLOW_LOOPBACK) || (o->network_flags & ~TD_NET_INSECURE_TLS)) {
        return TD_INVALID;
    }
    const auto out_size = out->struct_size;
    std::memset(out, 0, out_size);
    out->struct_size = out_size;
    out->abi_version = TD_ABI_VERSION;
    out->total_bytes = -1;

    try {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
            out->error = TD_ERROR_NETWORK;
            set_text(out->message, "HTTP library initialization failed");
            return TD_INTERNAL;
        }
        RepairHttpCtx ctx;
        ctx.url = o->url;
        if (!is_http_url(ctx.url)) {
            out->error = TD_ERROR_POLICY;
            set_text(out->message, "Only http and https URLs are supported");
            return TD_UNSUPPORTED;
        }
        ctx.allow_loopback = (o->flags & TD_TEST_ALLOW_LOOPBACK) != 0;
        ctx.insecure_tls = (o->network_flags & TD_NET_INSECURE_TLS) != 0;
        if (o->proxy && *o->proxy) {
            ctx.proxy = o->proxy;
            ctx.has_proxy = true;
            ctx.proxy_port = parse_proxy_port(ctx.proxy);
        }
        if (o->ca_bundle && *o->ca_bundle) ctx.ca_bundle = o->ca_bundle;
        ctx.connect_ms = o->connect_timeout_ms ? o->connect_timeout_ms : 15000;
        ctx.read_ms = o->read_timeout_ms ? o->read_timeout_ms : 30000;
        for (uint32_t i = 0; i < o->header_count; ++i) {
            if (!o->headers[i].name || !o->headers[i].value) return TD_INVALID;
            auto k = to_lower(o->headers[i].name);
            if (k == "range" || k == "if-range" || k == "host" || k == "content-length" || k == "accept-encoding")
                continue;
            ctx.headers.emplace_back(o->headers[i].name, o->headers[i].value);
        }

        const auto path = td::native_path(td::fs::path(std::u8string(
            reinterpret_cast<const char8_t*>(o->local_path), std::strlen(o->local_path))));
        if (!td::fs::exists(path) || td::fs::is_directory(path)) {
            out->error = TD_ERROR_STORAGE;
            set_text(out->message, "Local partial file does not exist");
            return TD_IO_ERROR;
        }
        const uint64_t local_size = td::target_size(path);

        // 1. Probe remote total size and Range support via Range: bytes=0-0
        std::vector<char> probe_byte;
        ctx.mem_sink = &probe_byte;
        ctx.expected_len = 1;
        ctx.written = 0;
        const CURLcode probe_rc = perform_range_get(ctx, "0-0");
        out->http_status = static_cast<uint32_t>(ctx.status);
        if (ctx.address_rejected) {
            out->error = TD_ERROR_POLICY;
            set_text(out->message, "Destination rejected by network policy");
            return TD_OK;
        }
        if (ctx.status != 206) {
            out->error = (ctx.status == 200) ? TD_ERROR_RANGE : (probe_rc == CURLE_OK ? TD_ERROR_HTTP : TD_ERROR_NETWORK);
            set_text(out->message, ctx.status == 200 ? "Server does not support Range resume" : "Remote probe failed");
            return TD_OK;
        }
        uint64_t cr_start = 0, remote_total = 0;
        if (!parse_content_range(ctx.content_range, cr_start, remote_total) || cr_start != 0) {
            out->error = TD_ERROR_RANGE;
            set_text(out->message, "Invalid remote Content-Range");
            return TD_OK;
        }
        out->total_bytes = static_cast<int64_t>(remote_total);
        if (local_size > remote_total) {
            out->error = TD_ERROR_INTEGRITY;
            set_text(out->message, "Local file is larger than remote target; aborted to protect file");
            return TD_OK;
        }

        std::unique_ptr<FILE, decltype(&std::fclose)> file(td::open_target(path, true), std::fclose);
        if (!file) {
            out->error = TD_ERROR_STORAGE;
            set_text(out->message, "Cannot open local partial file for read/write");
            return TD_IO_ERROR;
        }

        auto fetch_remote_slice = [&](uint64_t start, uint64_t end_excl, std::vector<char>& dst) -> bool {
            dst.clear();
            ctx.mem_sink = &dst;
            ctx.file_sink = nullptr;
            ctx.expected_len = end_excl - start;
            ctx.written = 0;
            const auto range_str = std::to_string(start) + "-" + std::to_string(end_excl - 1);
            const auto rc = perform_range_get(ctx, range_str);
            out->http_status = static_cast<uint32_t>(ctx.status);
            return rc == CURLE_OK && ctx.status == 206 && dst.size() == ctx.expected_len;
        };

        uint64_t valid_len = local_size;
        uint64_t stripped_zero = 0;

        if (local_size > 0) {
            const uint64_t tail_start = local_size > kSampleBytes ? (local_size - kSampleBytes) : 0;
            const auto local_tail = read_local_slice(file.get(), tail_start, static_cast<size_t>(local_size - tail_start));
            std::vector<char> remote_tail;
            if (!fetch_remote_slice(tail_start, local_size, remote_tail)) {
                out->error = TD_ERROR_NETWORK;
                set_text(out->message, "Failed to fetch remote tail verification sample");
                return TD_OK;
            }
            const bool tail_matched = (local_tail == remote_tail);
            if (!tail_matched) {
                const uint64_t nz_end = find_last_nonzero_end(file.get(), local_size);
                if (nz_end < local_size) {
                    stripped_zero = local_size - nz_end;
                    valid_len = nz_end;
                }
            }
            if (valid_len > 0) {
                const uint64_t head_len = std::min<uint64_t>(kSampleBytes, valid_len);
                const auto local_head = read_local_slice(file.get(), 0, static_cast<size_t>(head_len));
                std::vector<char> remote_head;
                if (!fetch_remote_slice(0, head_len, remote_head)) {
                    out->error = TD_ERROR_NETWORK;
                    set_text(out->message, "Failed to fetch remote head verification sample");
                    return TD_OK;
                }
                if (local_head != remote_head) {
                    out->error = TD_ERROR_INTEGRITY;
                    set_text(out->message, "Local file head fingerprint mismatch; aborted safely");
                    return TD_OK;
                }
                if (!tail_matched) {
                    if (stripped_zero == 0) {
                        out->error = TD_ERROR_INTEGRITY;
                        set_text(out->message, "Local file tail mismatch; aborted safely");
                        return TD_OK;
                    }
                    const uint64_t nt_start = valid_len > kSampleBytes ? (valid_len - kSampleBytes) : 0;
                    const auto new_local_tail = read_local_slice(file.get(), nt_start, static_cast<size_t>(valid_len - nt_start));
                    std::vector<char> new_remote_tail;
                    if (!fetch_remote_slice(nt_start, valid_len, new_remote_tail)) {
                        out->error = TD_ERROR_NETWORK;
                        set_text(out->message, "Failed to fetch remote boundary sample");
                        return TD_OK;
                    }
                    if (new_local_tail != new_remote_tail) {
                        out->error = TD_ERROR_INTEGRITY;
                        set_text(out->message, "Boundary fingerprint mismatch after stripping zero tail");
                        return TD_OK;
                    }
                }
            }
        }

        if (valid_len == remote_total) {
            out->reused_bytes = remote_total;
            out->repaired_bytes = 0;
            out->already_complete = 1;
            set_text(out->message, "File is already complete and verified");
            return TD_OK;
        }

        // Stream only missing bytes [valid_len, remote_total) in-place
        const uint64_t missing = remote_total - valid_len;
        ctx.mem_sink = nullptr;
        ctx.file_sink = file.get();
        ctx.file_offset = valid_len;
        ctx.expected_len = missing;
        ctx.written = 0;
        ctx.write_buf.clear();
        ctx.write_buf.reserve(kWriteBufBytes);

        const auto range_str = std::to_string(valid_len) + "-" + std::to_string(remote_total - 1);
        const auto rc = perform_range_get(ctx, range_str);
        out->http_status = static_cast<uint32_t>(ctx.status);
        if (!ctx.write_buf.empty() && !ctx.write_failed) {
            td::write_target_at(ctx.file_sink, ctx.file_offset + ctx.written, ctx.write_buf.data(), ctx.write_buf.size());
            ctx.written += ctx.write_buf.size();
            ctx.write_buf.clear();
        }
        td::sync_target(file.get());

        if (ctx.write_failed) {
            out->error = TD_ERROR_STORAGE;
            set_text(out->message, "Disk write failed during partial repair");
            return TD_OK;
        }
        if (ctx.status != 206) {
            out->error = (ctx.status == 200) ? TD_ERROR_RANGE : TD_ERROR_NETWORK;
            set_text(out->message, "Server did not honor Range during repair transfer");
            return TD_OK;
        }
        uint64_t got_start = 0, got_total = 0;
        if (!parse_content_range(ctx.content_range, got_start, got_total) || got_start != valid_len) {
            out->error = TD_ERROR_RANGE;
            set_text(out->message, "Unexpected Content-Range offset during repair");
            return TD_OK;
        }
        if (rc != CURLE_OK || ctx.written != missing) {
            out->error = TD_ERROR_NETWORK;
            out->reused_bytes = valid_len;
            out->repaired_bytes = ctx.written;
            out->stripped_zero_tail = stripped_zero;
            set_text(out->message, "Transfer ended early; written progress preserved for retry");
            return TD_OK;
        }
        if (td::target_size(path) != remote_total) {
            td::fs::resize_file(path, remote_total);
            td::sync_target(file.get());
        }

        out->error = TD_ERROR_NONE;
        out->reused_bytes = valid_len;
        out->repaired_bytes = ctx.written;
        out->stripped_zero_tail = stripped_zero;
        out->already_complete = 0;
        set_text(out->message, "Partial file repair completed");
        return TD_OK;
    } catch (const std::exception& e) {
        out->error = TD_ERROR_STORAGE;
        set_text(out->message, e.what());
        return TD_IO_ERROR;
    } catch (...) {
        out->error = TD_ERROR_STORAGE;
        set_text(out->message, "Partial file repair failed");
        return TD_INTERNAL;
    }
}
