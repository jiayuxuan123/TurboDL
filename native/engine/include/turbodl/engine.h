#ifndef TURBODL_ENGINE_H
#define TURBODL_ENGINE_H
#include <stdint.h>
#if defined(_WIN32)
#if defined(TD_ENGINE_BUILD)
#define TD_API __declspec(dllexport)
#else
#define TD_API __declspec(dllimport)
#endif
#else
#define TD_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif

#define TD_ABI_VERSION 1u
typedef struct td_engine td_engine;
typedef uint64_t td_task_id;
enum td_result { TD_OK=0, TD_INVALID=1, TD_NOT_FOUND=2, TD_BUSY=3, TD_IO_ERROR=4, TD_UNSUPPORTED=5, TD_INTERNAL=6 };
enum td_state { TD_QUEUED=0, TD_PROBING=1, TD_TRANSFERRING=2, TD_PAUSING=3, TD_PAUSED=4, TD_VERIFYING=5, TD_COMPLETED=6, TD_FAILED=7, TD_CANCELLED=8 };
enum td_command { TD_PAUSE=1, TD_RESUME=2, TD_CANCEL=3 };
enum td_error { TD_ERROR_NONE=0, TD_ERROR_NETWORK=1, TD_ERROR_HTTP=2, TD_ERROR_STORAGE=3, TD_ERROR_INTEGRITY=4, TD_ERROR_SOURCE_CHANGED=5, TD_ERROR_IDENTITY_UNVERIFIABLE=6, TD_ERROR_RANGE=7, TD_ERROR_LOCKED=8, TD_ERROR_RATE_LIMITED=9, TD_ERROR_POLICY=10, TD_ERROR_TRUST=11, TD_ERROR_AUTH=12 };
enum td_flags { TD_TEST_ALLOW_LOOPBACK=1u };
enum td_transfer_flags { TD_TRANSFER_WHOLE_FILE=1u, TD_TRANSFER_RESTART_UNVERIFIABLE_CACHE=2u, TD_TRANSFER_SKIP_FINAL_HASH=4u, TD_TRANSFER_AUTO_CONCURRENCY=8u, TD_TRANSFER_DISABLE_DYNAMIC_SPLIT=16u, TD_TRANSFER_DISABLE_TAIL_ASSIST=32u, TD_TRANSFER_SLOW_START=64u };
enum td_network_flags { TD_NET_INSECURE_TLS=1u };
enum td_event_kind { TD_EVENT_STATE=1, TD_EVENT_PROGRESS=2 };

typedef struct td_engine_options {
    uint32_t struct_size;
    uint32_t abi_version;
    const char* checkpoint_directory;
    uint32_t max_active_tasks;
    uint32_t max_total_connections;
    uint64_t buffer_budget_bytes;
    uint32_t flags;
    uint32_t reserved;
    uint64_t global_speed_limit_bytes_per_second;
} td_engine_options;

typedef struct td_header { const char* name; const char* value; } td_header;
typedef struct td_network_options {
    uint32_t struct_size;
    uint32_t abi_version;
    const char* username;
    const char* password;
    const char* proxy;
    const char* ca_bundle;
    const char* ssh_known_hosts;
    const char* ssh_public_key;
    const char* ssh_private_key;
    const char* doh_url;
    uint32_t http_version;
    uint32_t reserved; /* bitmask of td_network_flags; 0 = verified TLS */
} td_network_options;
typedef struct td_transfer_policy {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t retry_count;
    uint32_t max_connections_per_host;
    const char* cooldown_group;
} td_transfer_policy;
typedef struct td_request_slice {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t offset;
    uint64_t length;
} td_request_slice;
typedef struct td_source_options td_source_options;
typedef struct td_task_options {
    uint32_t struct_size;
    uint32_t abi_version;
    const char* url;
    const char* destination;
    const char* stable_key;
    const char* expected_sha256;
    const td_header* headers;
    uint32_t header_count;
    uint32_t connections;
    uint64_t request_window_bytes;
    uint32_t connect_timeout_ms;
    uint32_t read_timeout_ms;
    const td_network_options* network;
    const td_transfer_policy* policy;
    const td_request_slice* slice;
    uint64_t maximum_response_bytes;
    const char* representation_id;
    /* Concurrent mirrors require an independently supplied SHA-256. Each
     * source owns its headers; credentials never migrate between mirrors. */
    const td_source_options* mirrors;
    uint32_t mirror_count;
    uint32_t reserved;
    const int64_t* expected_size;
    uint32_t transfer_flags;
    uint32_t reserved2;
} td_task_options;
struct td_source_options {
    uint32_t struct_size;
    uint32_t abi_version;
    const char* url;
    const td_header* headers;
    uint32_t header_count;
    uint32_t reserved;
    const char* representation_id;
};
typedef struct td_torrent_options {
    uint32_t struct_size;
    uint32_t abi_version;
    const char* torrent_file_or_magnet;
    const char* destination_directory;
    const char* stable_key;
    uint32_t peer_limit;
    uint32_t seed_seconds;
    const int32_t* selected_files;
    uint32_t selected_file_count;
    uint32_t reserved;
} td_torrent_options;

/* Optional tail of td_torrent_options. Zero means no per-task rate limit.
 * The process download limit still applies when this extension is omitted. */
typedef struct td_torrent_limits {
    td_torrent_options base;
    uint64_t download_bytes_per_second;
    uint64_t upload_bytes_per_second;
} td_torrent_limits;

enum td_media_protocol { TD_MEDIA_AUTO=0, TD_MEDIA_HLS=1, TD_MEDIA_DASH=2 };
enum td_media_stage { TD_MEDIA_RESOLVING=1, TD_MEDIA_DOWNLOADING=2, TD_MEDIA_PROCESSING=3, TD_MEDIA_SAVING=4, TD_MEDIA_DONE=5 };
typedef struct td_media_options {
    uint32_t struct_size;
    uint32_t abi_version;
    const td_task_options* transfer;
    uint32_t protocol;
    uint32_t parallel_segments;
    uint64_t maximum_bandwidth;
    uint64_t maximum_segment_bytes;
    const char* audio_language;
    const char* video_representation;
    const char* audio_representation;
    uint32_t recording_seconds; /* zero records a live source until finish() */
    uint32_t reserved;
} td_media_options;
typedef struct td_media_details {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t stage;
    uint32_t failure_stage;
    uint32_t tracks;
    uint32_t live;
    uint64_t media_units;
    uint64_t verified_units;
    uint64_t recorded_milliseconds;
} td_media_details;

typedef struct td_snapshot {
    uint32_t struct_size;
    uint32_t abi_version;
    td_task_id task_id;
    uint64_t generation;
    uint32_t state;
    uint32_t error;
    uint64_t downloaded_bytes;
    uint64_t durable_bytes;
    uint64_t wire_bytes;
    int64_t total_bytes;
    uint64_t request_count;
    uint32_t active_requests;
    uint32_t peak_active_requests;
    uint32_t http_status;
    uint32_t reserved;
    char sha256[65];
    char message[192];
} td_snapshot;

typedef struct td_event {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t sequence;
    uint32_t kind;
    uint32_t reserved;
    td_snapshot snapshot;
} td_event;

typedef struct td_resource_snapshot {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t admitted_tasks;
    uint64_t reserved_connections;
    uint64_t admitted_payload_bytes;
    uint64_t external_transfers;
    uint64_t queued_tasks;
} td_resource_snapshot;
/* Identity evidence, not verification success. An expected SHA-256 is
 * checked before TD_COMPLETED. A validator alone is not a content hash. */
enum td_identity { TD_UNVERIFIED=0, TD_VALIDATOR=1, TD_EXPECTED_SHA256=2 };
typedef struct td_transfer_stats {
    uint32_t struct_size, abi_version;
    uint64_t reused_bytes, invalidated_bytes, tail_handoffs, range_bytes;
    uint32_t concurrency_target, identity;
} td_transfer_stats;
TD_API int32_t td_task_transfer_stats(td_engine*, td_task_id, td_transfer_stats* out);

typedef struct td_http_metrics {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t finished_requests;
    uint64_t new_connections;
    uint64_t dns_microseconds_sum;
    uint64_t connect_microseconds_sum;
    uint64_t tls_microseconds_sum;
    uint64_t request_first_byte_microseconds_sum;
    uint64_t task_first_byte_microseconds;
    uint32_t negotiated_versions; /* bit 0 HTTP/1, bit 1 HTTP/2, bit 2 HTTP/3 */
    uint32_t active_streams;
    uint32_t active_connections;
    uint32_t peak_connections;
} td_http_metrics;

/* All UTF-8 strings and headers are copied before submit/create returns.
 * Handles belong to the caller until destroy. Calls may come from different
 * host threads. No callbacks or exceptions cross this ABI. poll is nonblocking.
 * Pause is acknowledged by TD_PAUSED only after I/O stops and progress is durable.
 * Destroy cancels outstanding I/O, joins the loop and releases all file locks.
 * TD_TEST_ALLOW_LOOPBACK is for local fixture hosts only, never public evidence.
 */
TD_API uint32_t td_abi_version(void);
TD_API int32_t td_engine_create(const td_engine_options*, td_engine** out);
TD_API int32_t td_engine_destroy(td_engine*);
/* Notify after a new default route is available. Coalesced on the reactor. */
TD_API int32_t td_engine_network_changed(td_engine*);
TD_API int32_t td_engine_set_speed_limit(td_engine*, uint64_t bytes_per_second);
/* Dynamically update the active task concurrency limit (1..64) without restarting active transfers. */
TD_API int32_t td_engine_set_max_active_tasks(td_engine*, uint32_t max_active_tasks);
/* Dynamically set or clear (0) a per-task download speed limit in bytes/sec on an existing task. */
TD_API int32_t td_task_set_speed_limit(td_engine*, td_task_id, uint64_t bytes_per_second);

/* Low-frequency runtime policy update mask for pluggable engine strategy layers.
 * Applied safely on the reactor control path without adding callbacks or hot-path overhead. */
enum td_policy_mask {
    TD_POLICY_CONNECTIONS    = 1u << 0,
    TD_POLICY_REQUEST_WINDOW = 1u << 1,
    TD_POLICY_TRANSFER_FLAGS = 1u << 2,
    TD_POLICY_HTTP_VERSION   = 1u << 3,
    TD_POLICY_SPEED_LIMIT    = 1u << 4,
    TD_POLICY_RETRY_DELAY_MS = 1u << 5
};
typedef struct td_task_policy_update {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t mask;
    uint32_t connections;
    uint64_t request_window_bytes;
    uint32_t transfer_flags;
    uint32_t http_version;
    uint64_t speed_limit_bytes_per_second;
    uint32_t retry_delay_ms;
    uint32_t reserved;
} td_task_policy_update;
TD_API int32_t td_task_apply_policy(td_engine*, td_task_id, const td_task_policy_update*);
/* Caller supplies an HTTP(S) URL in the options. Validate the file against
 * an ED2K link before completion. Embedded peer addresses are never dialed. */
TD_API int32_t td_ed2k_http_submit(td_engine*, const char* link, const td_task_options*, td_task_id* out);
TD_API int32_t td_task_submit(td_engine*, const td_task_options*, td_task_id* out);
/* Parse a bounded UTF-8 Metalink v3/v4 document and submit the selected file
 * through the same task lifecycle, network policy and resource domain.
 * Destination/stable key/credentials come from transfer, never XML paths.
 * file_name may be null only for a manifest containing exactly one file. */
TD_API int32_t td_metalink_submit(td_engine*, const char* manifest_utf8,
    uint32_t manifest_length, const char* base_url, const char* file_name,
    const td_task_options* transfer, td_task_id* out);
TD_API int32_t td_task_control(td_engine*, td_task_id, uint32_t command);
/* Replaces a paused/failed task's source. Resume is a separate command. */
TD_API int32_t td_task_replace_source(td_engine*, td_task_id, const td_source_options*);
/* Removes an inactive in-memory task; durable data is retained for re-submission. */
TD_API int32_t td_task_forget(td_engine*, td_task_id);
TD_API int32_t td_torrent_submit(td_engine*, const td_torrent_options*, td_task_id* out);
TD_API int32_t td_torrent_connect_peer(td_engine*, td_task_id, const char* address, uint16_t port);
TD_API int32_t td_media_submit(td_engine*, const td_media_options*, td_task_id* out);
/* Gracefully stop live recording and publish the recorded output. */
TD_API int32_t td_media_finish(td_engine*, td_task_id);
TD_API int32_t td_media_query(td_engine*, td_task_id, td_media_details* out);
TD_API int32_t td_task_query(td_engine*, td_task_id, td_snapshot* out);
/* Wait for and consume events. A timeout returns TD_OK with count zero.
 * Join all callers before destroying the engine, as with td_engine_poll. */
TD_API int32_t td_engine_wait(td_engine*, td_event* out, uint32_t capacity, uint32_t* count, uint32_t timeout_ms);
TD_API int32_t td_engine_poll(td_engine*, td_event* out, uint32_t capacity, uint32_t* count);
/* Feature report is a static, immutable UTF-8 JSON string owned by the library. */
TD_API const char* td_engine_capabilities(void);
typedef struct td_repair_options {
    uint32_t struct_size;
    uint32_t abi_version;
    const char* url;
    const char* local_path;
    const td_header* headers;
    uint32_t header_count;
    const char* proxy;
    const char* ca_bundle;
    uint32_t connect_timeout_ms;
    uint32_t read_timeout_ms;
    uint32_t flags;         /* TD_TEST_ALLOW_LOOPBACK */
    uint32_t network_flags; /* TD_NET_INSECURE_TLS */
} td_repair_options;
typedef struct td_repair_result {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t error;
    uint32_t http_status;
    int64_t total_bytes;
    uint64_t reused_bytes;
    uint64_t repaired_bytes;
    uint64_t stripped_zero_tail;
    uint32_t already_complete;
    uint32_t reserved;
    char message[192];
} td_repair_result;
/* Verifies head/tail fingerprints of an existing partial file against remote,
 * strips trailing zero-padded preallocation holes, and streams only missing
 * bytes in-place via HTTP Range without requiring extra disk space. */
TD_API int32_t td_repair_file(const td_repair_options* options, td_repair_result* out);
/* Process-wide admissions, not a claim to measure OS sockets or total RSS. */
TD_API int32_t td_engine_resources(td_resource_snapshot* out);
TD_API int32_t td_task_http_metrics(td_engine*, td_task_id, td_http_metrics* out);
/* Returns the last thread-local diagnostic message from a failed engine call, or "". */
TD_API const char* td_last_error(void);
#ifdef __cplusplus
}
#endif
#endif
