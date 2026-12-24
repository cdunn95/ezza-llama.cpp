#pragma once

#include "common.h"
#include "download.h"
#include "preset.h"
#include "server-common.h"
#include "server-http.h"
#include "server-models-sched.h"
#include "server-queue.h"
#include "server-session-state.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

/**
 * state diagram:
 *
 * DOWNLOADING ──► DOWNLOADED ──► (replaced by new instance)
 *
 * UNLOADED ──► LOADING ──► LOADED ◄──── SLEEPING
 *  ▲            │            │               ▲
 *  └───failed───┘            │               │
 *  ▲                         └──sleeping─────┘
 *  └────────unloaded─────────┘
 */
enum server_model_status {
    // TODO: also add downloading state when the logic is added
    SERVER_MODEL_STATUS_DOWNLOADING,
    SERVER_MODEL_STATUS_INCOMPLETE, // a download that never finished, listed without an instance
    SERVER_MODEL_STATUS_DOWNLOADED,
    SERVER_MODEL_STATUS_UNLOADED,
    SERVER_MODEL_STATUS_LOADING,
    SERVER_MODEL_STATUS_LOADED,
    SERVER_MODEL_STATUS_SLEEPING
};

enum server_model_source {
    SERVER_MODEL_SOURCE_PRESET,
    SERVER_MODEL_SOURCE_MODELS_DIR,
    SERVER_MODEL_SOURCE_CACHE,
    SERVER_MODEL_SOURCE_SPAWNED, // started through the service API with its own args
};

static std::string server_model_status_to_string(server_model_status status) {
    switch (status) {
        case SERVER_MODEL_STATUS_DOWNLOADING: return "downloading";
        case SERVER_MODEL_STATUS_INCOMPLETE:  return "incomplete";
        case SERVER_MODEL_STATUS_DOWNLOADED:  return "downloaded";
        case SERVER_MODEL_STATUS_UNLOADED:    return "unloaded";
        case SERVER_MODEL_STATUS_LOADING:     return "loading";
        case SERVER_MODEL_STATUS_LOADED:      return "loaded";
        case SERVER_MODEL_STATUS_SLEEPING:    return "sleeping";
        default:                              return "unknown";
    }
}

static std::string server_model_source_to_string(server_model_source source) {
    switch (source) {
        case SERVER_MODEL_SOURCE_PRESET:     return "preset";
        case SERVER_MODEL_SOURCE_MODELS_DIR: return "models_dir";
        case SERVER_MODEL_SOURCE_CACHE:      return "cache";
        case SERVER_MODEL_SOURCE_SPAWNED:    return "spawned";
        default:                             return "unknown";
    }
}

// per-replica CPU partition for duplicate models, computed at the spawn site
struct server_replica_partition {
    std::vector<int> slice;  // CPUs of this replica, empty = inherit the full set
    int total = 0;           // partitioned CPUs across all replicas, 0 = no partitioning
    int threads = 0;         // scaled --threads for the slice
    int threads_batch = 0;   // scaled --threads-batch for the slice
    int threads_http = 0;    // scaled HTTP pool for the slice
};

// declared metadata of one public model name; per-replica runtime state lives in replica_t
struct server_model_meta {
    server_model_source source = SERVER_MODEL_SOURCE_CACHE;
    common_preset preset;
    std::string name;
    std::set<std::string> aliases; // additional names that resolve to this model
    std::set<std::string> tags;    // informational tags, not used for routing
    std::vector<std::string> args; // args rendered at port 0, for /v1/models display
    int stop_timeout = 0; // seconds to wait before force-killing the model instance during shutdown
    bool hidden = false; // hidden from GET /models, but still accept if requested

    bool is_spawned() const {
        return source == SERVER_MODEL_SOURCE_SPAWNED;
    }

    // effective dupe settings, resolved from the model's INI keys, the router-global ones are ignored
    int   dupe_max = 1; // >= 1
    std::vector<std::string> dupe_devices; // ordered pool of eligible devices for additional replicas
    int   dupe_sleep_idle_seconds = -1; // <= 0 disables the idle sleep of this model's replicas
    int   dupe_queue_timeout = -1; // -1 = unset; >= 0 overrides the router-global queue timeout (0 = no timeout)
    std::string own_device; // the model's own --device before the router CLI overlay, "" when unset

    // the global --model-dupe-min is warm protection: clamp it to this model's max
    int effective_dupe_min(int global_min) const {
        return std::min(global_min, dupe_max);
    }
    json architecture = server_model_architecture_json(false, false, false, {"text"});
    uint32_t n_ctx_train = 0; // trained context, read from the GGUF metadata; 0 when unknown

    // render the child args for one replica at `port` into `out`, without mutating the preset;
    // a non-empty `device` replaces the inherited device selection for that replica; a
    // non-empty `part.slice` renders the replica's CPU partition (masks + scaled threads)
    void update_args(common_preset_context & ctx_presets, const std::string & bin_path, int port, std::vector<std::string> & out, const std::string & device = "", const server_replica_partition & part = {}) const;
    void update_caps(const common_params & base);
};

// internal replica key, "name#id": sched/queue/log labels only, never a public model name
std::string server_replica_key(const std::string & name, int replica_id);

// untrusted session header value -> "" (empty in, empty out), else 256-byte-truncated
// SHA-256, first 16 lowercase hex chars. the raw value is never stored or logged
std::string server_session_key_of(const std::string & raw);

// thrown when a queued request exceeds --model-dupe-queue-timeout, mapped to 503
struct server_queue_timeout_error : std::runtime_error {
    server_queue_timeout_error() : std::runtime_error("request queue timed out") {}
};

// load watchdog: a child that never reaches READY must not hold its waiter forever.
// the split between wedged and slow comes from what the child reports, not from a guess:
// a loading child emits a loading report at least every 200 ms and logs while it works, so
// silence of silent_ms means it is stuck, while a report keeps a slow load alive.
// absolute_ms backstops a child that keeps emitting output but never becomes ready.
// both bounds are far above any legitimate load, and neither depends on the queue timeout,
// so an unlimited queue keeps its meaning
static constexpr int64_t SERVER_LOAD_SILENT_MS = 5 * 60 * 1000;
static constexpr int  SERVER_LOAD_MAX_RETRIES  = 2;

// pure: true when the load that started at started_ms must be abandoned
bool server_load_watchdog_expired(int64_t now_ms, int64_t last_progress_ms, int64_t started_ms,
                                  int64_t silent_ms = SERVER_LOAD_SILENT_MS,
                                  int64_t absolute_ms = SERVER_LOAD_STALE_MS);

// stream watchdog: a response that already started streaming and then goes quiet has a stuck
// generator. a response that never streamed at all may legitimately stay quiet for its whole
// duration, so only the first case is judged and non-streaming requests are not covered
static constexpr int64_t SERVER_STREAM_SILENT_MS = 15 * 60 * 1000;

// one runtime instance of a model; id is 0-based and internal, the public name lives on meta
struct replica_t {
    int  id = 0;
    std::string device;                  // runtime assignment: model device or pool pick, "" = router default
    std::shared_ptr<server_subproc> subproc;
    int  port = 0;
    server_model_status status = SERVER_MODEL_STATUS_UNLOADED;
    int64_t last_used = 0;   // start of the last proxied request, for LRU
    int64_t last_active = 0; // end of the last proxied request or spawn, for router-side sleep
    std::vector<std::string> args; // args rendered for this replica (device/cpu-range differ)
    json loaded_info = nullptr; // info reflected via /v1/models; download progress while DOWNLOADING
    json progress = nullptr;   // load or download progress info, if any
    int  exit_code = 0; // exit code of the replica process (only valid if is_failed())
    int64_t last_exit_ms = 0; // time of the last child exit, for respawn backoff
    int64_t load_kill_ms = 0; // time the load watchdog last killed this child, 0 = never
    int  req_count = 0; // number of active proxied requests
    bool download_stop_requested = false; // a client asked the download to stop (pause or cancel)
    std::string owner_hash; // hashed session key of the owning session, "" = unassigned
    int64_t last_respawn_ms = 0; // crash re-spawn backoff for --model-dupe-min
    int64_t sleep_sent_ms = 0; // last sleep command sent to this replica, for send cooldown

    // router-owned prompt cache budget state: the aggregate RAM cache budget divided
    // over the live population, reconciled as the population changes
    int64_t kv_gen_sent      = -1;  // last kv-resize generation sent to this child
    int64_t kv_gen_pending   = -1;  // generation of the in-flight resize command, -1 = none
    int32_t kv_limit_mib     = 0;   // current assigned cap: spawn cap or last dispatched share
    int32_t kv_committed_mib = -1;  // cap acknowledged by the child, -1 = unknown
    int64_t kv_occupancy_bytes = 0; // last reported occupancy (used bytes, not capacity)
    bool    kv_cap_reported   = false; // the child acknowledged a cap for the current assignment
    bool    kv_degraded       = false; // an ack timed out: admission re-pushes and waits for a real ack
    int64_t kv_degraded_log_ms = 0;  // last degraded warning timestamp, for rate limiting
    int     kv_noack_n_left    = 0;  // LLAMA_SERVER_DEBUG_KV_NO_ACK_N budget for the pending generation
    int64_t kv_deferred_ms     = 0;  // ack-wait extension granted to the pending generation

    // LLAMA_SERVER_DEBUG_KV_REORDER holds one report back, released after the next report
    struct kv_reorder_stash_t {
        int64_t     generation = -1; // -1 = nothing held
        std::string status;
        int64_t     cap_mib    = 0;
        int64_t     occupancy  = 0;
    } kv_reorder_stash;

    // kv-resize test seams, inert when unset:
    // LLAMA_SERVER_DEBUG_KV_DROP drops the outgoing command (lost command)
    // LLAMA_SERVER_DEBUG_KV_DISCARD discards the applied report (lost acknowledgment)
    // LLAMA_SERVER_DEBUG_KV_STALE rewrites applied to ignored_stale (stale path)
    // LLAMA_SERVER_DEBUG_KV_NO_ACK discards every applied report (never acknowledges)
    // LLAMA_SERVER_DEBUG_KV_NO_ACK_N=<name>:<n> discards the first n applied reports of a generation
    // LLAMA_SERVER_DEBUG_KV_REORDER=<name> with LLAMA_SERVER_DEBUG_KV_REORDER_GEN=<gen> holds one
    // report back so a later one is processed first (out-of-order acknowledgment)

    // a spawned model runs in the cwd and with the extra env of the request that started it
    std::string              spawn_cwd = {};
    std::vector<std::string> spawn_env = {}; // KEY=VALUE

    // a spawned model stopped to make room keeps its entry, so an autoload runs it with the same args
    bool evicted = false;

    bool is_ready() const {
        return status == SERVER_MODEL_STATUS_LOADED;
    }

    bool is_running() const {
        return status == SERVER_MODEL_STATUS_LOADED || status == SERVER_MODEL_STATUS_LOADING || status == SERVER_MODEL_STATUS_SLEEPING;
    }

    bool is_ready_or_sleep() const {
        return status == SERVER_MODEL_STATUS_LOADED || status == SERVER_MODEL_STATUS_SLEEPING;
    }

    bool is_failed() const {
        return status == SERVER_MODEL_STATUS_UNLOADED && exit_code != 0;
    }

    // ask the child to exit (it handles the command on its stdin, see server_role::setup)
    void request_exit() const;
};

// pure placement decision: 1. unassigned ready-or-sleep replica in id order,
// 2. first UNLOADED replica with a free device while n_loaded < dupe_max.
// the device card (own_device) anchors the first instance: it is skipped once any instance
// of this model exists, so new replicas land on an unoccupied pool device instead.
// excluded holds replica ids with an in-flight load or a queued waiter.
// -1 when neither applies (the caller then evicts or queues)
int server_place_replica(const std::vector<replica_t> & replicas,
                         const std::vector<std::string> & occupied_devices,
                         int dupe_max, size_t n_loaded,
                         const std::vector<int> & excluded = {},
                         const std::string & own_device = "");

// effective dupe candidate set: the model device as the implicit first entry, then the pool, deduped in order
std::vector<std::string> server_effective_dupe_devices(const std::string & own_device,
                                                       const std::vector<std::string> & dupe_devices);

// rule-(a): no explicit max -> one instance per effective device.
// rule-(b): explicit max above the effective set with a pool and n_parallel<=1 -> throw.
int server_resolve_dupe_max(bool max_specified, int max_value,
                            const std::vector<std::string> & effective_devices,
                            bool pool_present, int n_parallel, const std::string & model_name);

// a download that never finished: the tag it was asked under, the sidecar kinds it
// pulls and the partial files its plan writes
struct server_unfinished_download {
    std::string                          model;
    std::vector<std::string>             sidecars;
    std::vector<common_download_partial> partials;
};

// the downloads that never finished, recorded next to the model cache. The cache names
// partial files after their content hash, so this record is the only trace of what is
// still incomplete: it lets a restarted router list, resume or remove them
// a partial another recorded download also writes is never deleted
// these functions are thread-safe
struct server_unfinished_downloads {
    // read the record an earlier run left
    void load();

    // record a download that starts, replacing an earlier record of the same model,
    // and delete the partials of that record the new plan no longer writes
    void add(const server_unfinished_download & download);

    // forget a download whose files are complete
    void forget(const std::string & model);

    // forget a download and delete its partials; returns false when it is not recorded
    bool remove(const std::string & model);

    // drop the sidecar `kind` from a download and delete its partials; returns false
    // when the download is not recorded with that kind
    bool remove_sidecar(const std::string & model, const std::string & kind);

    // every recorded download
    std::vector<server_unfinished_download> get_all();

private:
    std::mutex mutex;
    std::vector<server_unfinished_download> downloads;

    // write the record back; callers hold the mutex
    void save();

    // delete the partials of `parts` no recorded download writes; callers hold the mutex
    void delete_partials(const std::vector<common_download_partial> & parts);
};

// broadcasts model events to the clients of GET /models/sse, used by both router and single-model mode
struct server_models_sse {
    // send the last event to each new client, for single-model mode where GET /models is unavailable while loading
    const bool replay_last;

    server_models_sse(bool replay_last = false) : replay_last(replay_last) {}

    // thread-safe
    void notify(const std::string & event, const std::string & model_id, const json & data = nullptr);

    // handler for GET /models/sse, a client is disconnected once should_stop() returns true
    server_http_context::handler_t make_handler(std::function<bool()> should_stop);

private:
    std::mutex      mutex;
    json            last_event;
    server_response queue;
};

struct server_models_routes;
struct server_monitor; // defined in server-models.cpp

// the last lines a child wrote, for the service logs route; closed once the child exited
struct server_log_ring {
    static constexpr size_t max_lines = 2000;

    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::string> lines;
    uint64_t first  = 0; // sequence number of lines.front()
    bool     closed = false;

    void push(const std::string & line) {
        std::lock_guard<std::mutex> lk(mutex);
        lines.push_back(line);
        if (lines.size() > max_lines) {
            lines.pop_front();
            first++;
        }
        cv.notify_all();
    }

    void close() {
        std::lock_guard<std::mutex> lk(mutex);
        closed = true;
        cv.notify_all();
    }

    // the lines from `seq` on, waiting up to timeout_ms for new ones; false once closed and drained
    bool read(uint64_t & seq, std::vector<std::string> & out, int timeout_ms) {
        std::unique_lock<std::mutex> lk(mutex);
        cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&]() { return closed || first + lines.size() > seq; });
        if (seq < first) {
            seq = first; // the reader fell behind the ring
        }
        for (size_t i = seq - first; i < lines.size(); i++) {
            out.push_back(lines[i]);
        }
        seq = first + lines.size();
        return !(closed && out.empty());
    }
};

// replica-aggregated view of one model for the routes and /v1/models
struct server_model_view {
    server_model_meta meta;
    server_model_status status = SERVER_MODEL_STATUS_UNLOADED; // aggregated over replicas
    bool running = false; // any replica is_running()
    std::vector<std::string> args; // display args: meta.args, or a loaded replica's when multi-replica
    json loaded_info = nullptr; // from the first loaded replica
    int  exit_code = 0;
    bool failed = false;
    server_model_memory_info memory; // measurement state of the model
    std::vector<replica_t> replicas; // snapshot, for replica-level checks in the routes
};

#include <sched.h>

static std::string kv_render_cpus(const bool (&m)[GGML_MAX_N_THREADS]) {
    std::string r;
    int s = -1;
    for (int i = 0; i <= GGML_MAX_N_THREADS; i++) {
        if (i < GGML_MAX_N_THREADS && m[i]) { if (s < 0) s = i; continue; }
        if (s >= 0) {
            r += (r.empty() ? "" : ",") + std::to_string(s);
            if (i - 1 > s) r += "-" + std::to_string(i - 1);
            s = -1;
        }
    }
    return r;
}

static inline bool kv_parse_range_local(const std::string & v, bool (&m)[GGML_MAX_N_THREADS]) {
    for (int i = 0; i < GGML_MAX_N_THREADS; i++) m[i] = false;
    if (v.empty()) return false;
    size_t pos = 0;
    while (pos < v.size()) {
        const size_t comma = v.find(',', pos);
        const std::string seg = v.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        const size_t dash = seg.find('-');
        long lo = 0, hi = 0;
        if (dash == std::string::npos) {
            char * end = nullptr;
            lo = strtol(seg.c_str(), &end, 10);
            if (end == seg.c_str() || *end != '\0') return false;
            hi = lo;
        } else {
            char * end1 = nullptr;
            lo = strtol(seg.substr(0, dash).c_str(), &end1, 10);
            if (end1 == seg.c_str() || *end1 != '\0') return false;
            char * end2 = nullptr;
            hi = strtol(seg.c_str() + dash + 1, &end2, 10);
            if (end2 == seg.c_str() + dash + 1 || *end2 != '\0') return false;
        }
        if (lo < 0 || hi < lo || lo >= GGML_MAX_N_THREADS || hi >= GGML_MAX_N_THREADS) return false;
        for (long i = lo; i <= hi; i++) m[i] = true;
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return true;
}

// SMT-aware CPU partitioning for duplicate replicas. eff_cpus: ascending logical CPU
// indices of the runtime affinity set; kv_cpus removed first by set difference; siblings:
// cpu -> sibling list from the sysfs topology, absent file -> no entry. Both siblings of a
// physical core stay in one slice when the pairing fits the available set, a lone surviving
// sibling forms a single-CPU unit. Returns dupe_max contiguous slices over the units in
// ascending order, remainder units to the lowest replica ids. Empty result = fewer units
// than replicas: no partitioning, callers render nothing and children inherit the full set.
static inline std::vector<std::vector<int>> server_partition_cpus(
        const std::vector<int> & eff_cpus, const std::set<int> & kv_cpus, int dupe_max,
        const std::map<int, std::vector<int>> & siblings) {
    std::vector<int> avail;
    for (int c : eff_cpus) {
        if (!kv_cpus.count(c)) avail.push_back(c);
    }
    if (dupe_max <= 1) return {avail};

    std::vector<std::vector<int>> units;
    std::vector<bool> used(GGML_MAX_N_THREADS, false);
    for (int c : avail) {
        if (used[c]) continue;
        std::vector<int> unit{c};
        used[c] = true;
        auto it = siblings.find(c);
        if (it != siblings.end()) {
            for (int s : it->second) {
                if (s >= 0 && s < GGML_MAX_N_THREADS && !used[s]
                        && std::binary_search(avail.begin(), avail.end(), s)) {
                    unit.push_back(s);
                    used[s] = true;
                }
            }
        }
        std::sort(unit.begin(), unit.end());
        units.push_back(std::move(unit));
    }
    if ((int) units.size() < dupe_max) return {};

    const int base = (int) units.size() / dupe_max;
    const int rem  = (int) units.size() % dupe_max;
    std::vector<std::vector<int>> slices;
    size_t pos = 0;
    for (int k = 0; k < dupe_max; k++) {
        std::vector<int> slice;
        for (int n = base + (k < rem ? 1 : 0); n > 0; n--) {
            for (int c : units[pos++]) slice.push_back(c);
        }
        std::sort(slice.begin(), slice.end());
        slices.push_back(std::move(slice));
    }
    return slices;
}

// render a CPU slice as the arbitrarily-long hex mask form of --cpu-mask
static inline std::string server_render_cpu_mask(const std::vector<int> & cpus) {
    bool mask[GGML_MAX_N_THREADS] = {false};
    int hi = -1;
    for (int c : cpus) {
        if (c >= 0 && c < GGML_MAX_N_THREADS) {
            mask[c] = true;
            hi = std::max(hi, c);
        }
    }
    if (hi < 0) return "0x0";
    std::string out;
    // digits cover full 4-bit groups down from the top group of the highest set bit,
    // matching --cpu-mask parsing: leftmost digit = highest bits, partial bottom group shifts
    for (int bit = hi | 3; bit >= 0; bit -= 4) {
        int nib = 0;
        int cnt = 0;
        for (int b = bit; b > bit - 4 && b >= 0; b--, cnt++) nib = (nib << 1) | (mask[b] ? 1 : 0);
        nib <<= 4 - cnt;
        out += "0123456789ABCDEF"[nib];
    }
    return "0x" + out;
}

// true when any new-KV placement var is set: the inference-priority scheduling
// (sweep deferral gate, permit coordination) activates, legacy configs are untouched
static inline bool server_kv_new_config(const common_params & params) {
    return !params.kv_cpu_range.empty() || !params.kv_cpu_strict.empty() || !params.kv_threads.empty();
}

// KV coordination validation surfaces: one entry per configured inference-affinity source
struct kv_affinity_surface {
    std::string source; // provenance label: ".env" or router definition "<section>"
    std::string param;  // CPU_RANGE / CPU_RANGE_BATCH / CPU_MASK / CPU_MASK_BATCH
    std::string value;  // verbatim config value
};
static inline void server_validate_kv_config(const common_params & params, const std::vector<kv_affinity_surface> & surfaces) {
    const bool range_set = !params.kv_cpu_range.empty();
    const bool strict_set = !params.kv_cpu_strict.empty();
    const bool threads_set = !params.kv_threads.empty();
    if (!range_set && !strict_set && !threads_set) return;
    bool kv_mask[GGML_MAX_N_THREADS] = {false};
    int kv_n = 0;
    if (range_set) {
        if (!kv_parse_range_local(params.kv_cpu_range, kv_mask)) {
            throw std::invalid_argument("KV_CPU_RANGE is malformed or reversed: '" + params.kv_cpu_range + "'");
        }
        cpu_set_t allowed;
        bool bad_mask[GGML_MAX_N_THREADS] = {false};
        if (sched_getaffinity(0, sizeof(allowed), &allowed) == 0) {
            for (int i = 0; i < GGML_MAX_N_THREADS; i++) bad_mask[i] = kv_mask[i] && !CPU_ISSET(i, &allowed);
        }
        const std::string bad = kv_render_cpus(bad_mask);
        if (!bad.empty()) throw std::invalid_argument("KV_CPU_RANGE references unavailable CPU(s): " + bad);
        for (int i = 0; i < GGML_MAX_N_THREADS; i++) kv_n += kv_mask[i];
    }
    if (strict_set) {
        if (params.kv_cpu_strict != "0" && params.kv_cpu_strict != "1") throw std::invalid_argument("KV_CPU_STRICT must be 0 or 1");
        if (params.kv_cpu_strict == "1" && !range_set) throw std::invalid_argument("KV_CPU_STRICT requires KV_CPU_RANGE (strict needs a range to bind)");
    }
    if (threads_set) {
        char * end = nullptr;
        const long v = strtol(params.kv_threads.c_str(), &end, 10);
        if (end == nullptr || *end != '\0' || v <= 0) throw std::invalid_argument("KV_THREADS must be positive");
        if (range_set && (int) v > kv_n) throw std::invalid_argument("KV_THREADS (" + params.kv_threads + ") exceeds the CPU count of KV_CPU_RANGE (" + std::to_string(kv_n) + ")");
    }
    if (!range_set) return;
    for (const auto & sf : surfaces) {
        if (sf.value.empty()) continue;
        bool sm[GGML_MAX_N_THREADS] = {false};
        if (sf.param.find("MASK") != std::string::npos) {
            const unsigned long m = strtoul(sf.value.c_str() + (sf.value.compare(0, 2, "0x") == 0 ? 2 : 0), nullptr, 16);
            for (int i = 0; i < 64 && i < GGML_MAX_N_THREADS; i++) sm[i] = (m >> i) & 1;
        } else if (!kv_parse_range_local(sf.value, sm)) continue;
        bool ov[GGML_MAX_N_THREADS] = {false};
        bool any = false;
        for (int i = 0; i < GGML_MAX_N_THREADS; i++) { ov[i] = kv_mask[i] && sm[i]; any = any || ov[i]; }
        if (!any) continue;
        const bool batch = sf.param.find("BATCH") != std::string::npos;
        throw std::invalid_argument("ERROR: CPU affinity overlap detected in " + sf.source + ": " + sf.param + "=" + sf.value +
            " conflicts with KV_CPU_RANGE=" + params.kv_cpu_range + ". Overlapping logical CPUs: " + kv_render_cpus(ov) +
            ". " + (batch ? "Batch inference and persistent KV cache CPU ranges must not overlap." : "Inference and persistent KV cache CPU ranges must not overlap."));
    }
}

struct server_models {
    friend struct server_models_routes;
    friend struct server_models_sched;
    friend struct server_monitor;
    // test-only: the component test drives kv_admit on crafted replica state
    struct kv_admit_test;
    friend struct kv_admit_test;
    // test-only: the component test stamps a replica the way the monitor does before a kill
    struct load_watchdog_test;
    friend struct load_watchdog_test;

public:
    struct instance_t {
        server_model_meta meta;              // declared meta only, see server_model_meta
        std::vector<replica_t> replicas;     // size = the model's effective dupe max, 1 when disabled
        // memory measurement state, shared by the replicas of one model
        server_model_memory_info memory = {};

        // the entry a spawned model took the name of, put back when it exits
        std::optional<server_model_meta> shadow = std::nullopt;

        // the output of this child, also in log_rings under the model name
        std::shared_ptr<server_log_ring> log = nullptr;

        // ask the child to exit (it handles the command on its stdin, see server_role::setup)
        void request_exit() const;

        int effective_dupe_min(int global_min) const { return meta.effective_dupe_min(global_min); }
    };

private:
    std::mutex mutex;
    std::condition_variable cv;
    std::map<std::string, instance_t> mapping;

    // replicas asked to stop, keyed by replica key "name#id",
    // still counted as running until the monitor records their exit
    std::set<std::string> stopping_models;

    // provisional device reservations of pool replicas admitted but not spawned yet,
    // device -> replica key. a reserved device is occupied for every placement decision
    // until the spawn lands or the admission is abandoned
    std::map<std::string, std::string> device_reservations;

    void release_device_reservation(const std::string & device, const std::string & key);
    void release_admission_charge(const std::string & name, int replica_id);

    // downloads that never finished, with the sidecar kinds they pull
    server_unfinished_downloads unfinished_downloads;

    // set to true while load_models() is executing a reload; load() will wait until clear
    bool is_reloading = false;

    // aggregate RAM prompt cache budget (MiB) over the live population, 0 = static mode
    // (budget unset, or the model presets disagree: keep the static per-spawn division)
    int64_t kv_budget_mib   = 0;
    bool    kv_budget_warned = false; // the preset-mismatch warning fires once

    // resolve the aggregate budget from the current mapping, false = static mode; need mutex held
    bool kv_aggregate_mode();
    // dispatch a kv-resize command to one replica, gen = kv_gen_sent + 1; need mutex held
    void kv_send_resize(const std::string & name, int replica_id, int32_t limit_mib, bool resend);
    // recompute the shares of the live population and dispatch the changes; need mutex held
    void kv_reconcile();
    // admission ordering: reduce the existing replicas to the share of the new population
    // and wait for the applied acks; returns the reserved share, -1 in static mode,
    // throws to defer the admission when a reduction is not acknowledged
    int32_t kv_admit(const std::string & name, int replica_id, std::unique_lock<std::mutex> & lk, int64_t queue_deadline_ms);
    // apply one kv-resize report from a child; need mutex NOT held
    void handle_kv_resize_report(const std::string & name, int replica_id, int64_t generation,
            const std::string & status, int64_t cap_mib, int64_t occupancy);

    // if true, the next get_meta() will trigger a reload of model list
    bool need_reload = false;

    // models marked with load-on-startup, unset once load_startup_models() drains it
    // no value means the startup phase is over, so a reload must not queue anything
    std::optional<std::vector<std::string>> startup_models{std::in_place};

public:
    // session key -> (model, replica) that currently serves the session, lets the resumable
    // stream routes go straight to the owning child. keyed on the hashed session key, never the
    // raw header value. owns its lock, one mutex per struct
    struct conv_model_tracker {
        // why a ticket stopped being the live one, so the caller reports the true cause
        enum class ticket_death { stopped, superseded, reclaimed };

        struct entry_t {
            std::string model;
            int         replica_id; // -1 = "any replica" (legacy path, session header absent)
            uint64_t    ticket;
            int64_t     ts_ms; // last touch, for --model-dupe-affinity-ttl
        };

        // seconds before an entry expires, -1 disables; set from params by the owner
        int64_t ttl_ms = -1;

        // returns the ticket of this registration, 0 when nothing was registered. erasing or
        // replacing the entry invalidates the ticket, which is how a stop cancels a request
        // parked in the model load wait
        uint64_t remember(const std::string & key, const std::string & model, int replica_id) {
            if (key.empty() || model.empty()) {
                return 0;
            }
            std::lock_guard<std::mutex> lock(mu);
            const bool replaced = map.count(key) > 0;
            uint64_t ticket = next_ticket++;
            map[key] = { model, replica_id, ticket, ggml_time_ms() };
            if (replaced) {
                death_causes[key] = ticket_death::superseded;
            } else {
                death_causes.erase(key);
            }
            return ticket;
        }

        bool alive(const std::string & key, uint64_t ticket) {
            return alive(key, ticket, nullptr);
        }

        // false means the ticket is no longer live; cause reports why it died
        bool alive(const std::string & key, uint64_t ticket, ticket_death * cause) {
            std::lock_guard<std::mutex> lock(mu);
            auto it = map.find(key);
            if (it != map.end() && it->second.ticket == ticket) {
                return true;
            }
            if (cause != nullptr) {
                auto cit = death_causes.find(key);
                *cause = cit != death_causes.end() ? cit->second : ticket_death::stopped;
            }
            return false;
        }

        std::optional<entry_t> lookup(const std::string & key) {
            return lookup_at(key, ggml_time_ms());
        }

        // deterministic-ttl seam: lookup_at(key, now) with an expired entry erased
        std::optional<entry_t> lookup_at(const std::string & key, int64_t now_ms) {
            if (key.empty()) {
                return std::nullopt;
            }
            std::lock_guard<std::mutex> lock(mu);
            auto it = map.find(key);
            if (it == map.end()) {
                return std::nullopt;
            }
            if (ttl_ms >= 0 && now_ms - it->second.ts_ms > ttl_ms) {
                death_causes[it->first] = ticket_death::reclaimed;
                map.erase(it);
                return std::nullopt;
            }
            entry_t e = it->second;
            e.ts_ms = now_ms; // refresh on touch
            it->second = e;
            return e;
        }

        // returns and erases an expired entry, so the caller can also clear the owner
        // binding the stale entry held (ttl expiry releases ownership)
        std::optional<entry_t> take_if_expired(const std::string & key, int64_t now_ms) {
            if (key.empty()) {
                return std::nullopt;
            }
            std::lock_guard<std::mutex> lock(mu);
            auto it = map.find(key);
            if (it == map.end() || ttl_ms < 0 || now_ms - it->second.ts_ms <= ttl_ms) {
                return std::nullopt;
            }
            entry_t e = it->second;
            death_causes[it->first] = ticket_death::reclaimed;
            map.erase(it);
            return e;
        }

        void forget(const std::string & key) {
            if (key.empty()) {
                return;
            }
            std::lock_guard<std::mutex> lock(mu);
            map.erase(key);
            death_causes[key] = ticket_death::stopped;
        }

        // crash/evict path: invalidate the tickets of one replica, keep the other replicas
        void forget_replica(const std::string & model, int replica_id) {
            std::lock_guard<std::mutex> lock(mu);
            for (auto it = map.begin(); it != map.end();) {
                if (it->second.model == model && it->second.replica_id == replica_id) {
                    death_causes[it->first] = ticket_death::reclaimed;
                    it = map.erase(it);
                } else {
                    ++it;
                }
            }
        }

      private:
        std::mutex                                     mu;
        uint64_t                                       next_ticket = 1;
        std::unordered_map<std::string, entry_t>       map;
        std::unordered_map<std::string, ticket_death>  death_causes;
    };

private:
    common_preset_context ctx_preset;

    common_params base_params;
    std::string bin_path;
    std::vector<std::string> base_env;
    common_preset base_preset; // base preset from llama-server CLI args

    // request queue (models_max) and memory accounting
    std::unique_ptr<server_models_sched> sched;

    // if true, add some delay to simulate works (useful for testing)
    bool debug_fake_timing = false;

    // the recent output of each child, by model name; guarded by logs_mutex
    std::mutex logs_mutex;
    std::map<std::string, std::shared_ptr<struct server_log_ring>> log_rings;
    // not thread-safe, caller must hold mutex
    void add_model(server_model_meta && meta);

    // ask the monitor to stop one replica; send_exit is false for a child that was already force-killed
    // not thread-safe, caller must hold mutex
    void request_stop(const std::string & name, int replica_id, bool send_exit = true);

    // let the monitor watch a child; kill_after > 0 force-kills it after that many seconds
    void watch_child(const std::string & name, std::shared_ptr<server_subproc> proc, server_role_type role, int port, int kill_after = 0);

    // called by the monitor when the load watchdog kills a child that never became ready:
    // a waiter reads the stamp and retries the load instead of failing the request
    void mark_load_watchdog(const std::string & name, int replica_id);

    // called by the monitor once a child exited and was reaped
    void on_child_exit(const std::string & name, const std::shared_ptr<server_subproc> & proc, server_role_type role, int replica_id, int exit_code);

    // notify SSE clients
    void notify_sse(const std::string & event, const std::string & model_id, const json & data = nullptr);

    // true once ggml_backend_load_all() ran, for the device-name validation of dupe device pools
    bool backends_loaded = false;
    void ensure_ggml_backends();

    // resolve the per-model dupe settings over the router-global defaults, throws on a conflict
    void resolve_dupe_settings(server_model_meta & meta);

    // persist/restore hook around eviction/sleep, null = no-op
    std::unique_ptr<server_session_store> session_store;

    // router-level dupe metrics, rendered by get_router_metrics
    std::atomic<int64_t> metric_affinity_hits   { 0 };
    std::atomic<int64_t> metric_affinity_misses { 0 };
    std::atomic<int64_t> metric_replica_spawned { 0 };
    std::atomic<int64_t> metric_replica_evicted { 0 };
    std::atomic<int64_t> metric_ownership_swap { 0 };
    std::atomic<int64_t> metric_session_restore { 0 };
    std::atomic<int64_t> metric_replica_sleep   { 0 };

    // periodic idle-sleep check; the per-model key decides, so the thread always runs
    std::thread         dupe_sleep_thread;
    std::atomic<bool>   dupe_sleep_stop { false };
    void dupe_sleep_loop();

    // command one replica's child to sleep through its normal idle-sleep path
    // caller must hold mutex
    void command_replica_sleep(const std::string & name, const replica_t & rep);

    // evict one replica: persist hook, ticket invalidation, log, metric, request_stop
    // caller must hold mutex
    void evict_replica(const std::string & name, int replica_id, const std::string & owner_hash);

public:
    // conv_id -> model tracker for the resumable stream routes, owns its lock
    conv_model_tracker conv_models;

    // test seam: when non-empty, a competing placement runs in the bind->handoff window to
    // deterministically exercise the reservation race (LLAMA_SERVER_DEBUG_ADMISSION_SEAM)
    std::string admission_seam_key;

    // test seams: cancel lands a ticket kill in the bind->handoff window; proxy_fail forces a
    // connection failure at the proxy handoff; target_dead simulates a child death at the
    // running check (LLAMA_SERVER_DEBUG_ADMISSION_CANCEL / _PROXY_FAIL / _TARGET_DEAD)
    bool admission_seam_cancel = false;
    bool admission_proxy_fail = false;
    bool admission_target_dead = false;

    server_models(const common_params & params, int argc, char ** argv);
    ~server_models();

    server_models_sse sse; // for real-time updates via SSE endpoint

    // (re-)load the list of models from various sources and prepare the metadata mapping
    // - if this is called the first time, simply populate the metadata
    // - if this is called subsequently (e.g. when refreshing from disk):
    //   - if a model is running but updated or removed from the source, it will be unloaded
    //   - if a model is not running, it will be added or updated according to the source
    void load_models();

    // lazy-load startup_models, to be called after main() setup phase
    void load_startup_models();

    // check if a model instance exists (thread-safe)
    bool has_model(const std::string & name);

    // downloads that never finished, with their sidecar kinds (thread-safe)
    std::vector<server_unfinished_download> unfinished_downloads_get();

    // drop a download that will never be resumed, its record and its partial files;
    // throws for a name that is not recorded (thread-safe)
    void unfinished_downloads_remove(const std::string & name);

    // remove the sidecar `kind` of a model that is not in use, its files and partials (thread-safe)
    bool remove_sidecar(const std::string & name, const std::string & kind);

    // activity checks on one instance snapshot, for the service-mode lease
    static bool instance_running(const instance_t & inst);
    static server_model_status instance_download_status(const instance_t & inst);

    // replica-aggregated view of one model, aliases resolved (thread-safe)
    std::optional<server_model_view> get_view(const std::string & name);

    // views of all models (thread-safe)
    std::vector<server_model_view> get_all_views();

    // hashed session key of a raw request header value, see server_session_key_of()
    std::string session_key_of(const std::string & raw) {
        return server_session_key_of(raw);
    }

    // bind/unbind the owning session of one replica; no-ops when the replica is gone
    void bind_owner(const std::string & name, int replica_id, const std::string & key);
    void unbind_owner(const std::string & name, int replica_id, const std::string & key);

    // release a session: clear the owner binding when the entry owns a replica, then forget
    void release_session(const std::string & key);

    // placement decision for a new session, may evict an idle replica (persist hook first)
    // caller does not hold mutex; returns the replica id to place onto
    // out_reserved, when set, reports that the swap reservation on the returned replica
    // must be released by the caller once the incoming session is bound
    int place_replica(const std::string & name, const std::string & key, bool * out_reserved = nullptr);

    // one SRV_INF placement line, hashed key only
    void log_placement(const std::string & key, const std::string & name, int replica_id, const std::string & why);

    // a rejoining session lands on a replica that slept or was reloaded: surface a
    // persisted state record if one exists, the child's cache tiers decide the reuse
    void signal_session_restore(const std::string & name, int replica_id, const std::string & key);

    struct load_options {
        server_role_type role = SERVER_ROLE_INSTANCE;
        // used for spawning a downloading child process
        std::optional<server_model_meta> custom_meta = std::nullopt;
        // download mode: the sidecar kinds pulled with the model, as -hf would, and
        // the partial files the download plan writes
        std::vector<std::string>             sidecars;
        std::vector<common_download_partial> partials;
        // absolute ms by which the admission waits must end, 0 = unlimited
        int64_t queue_deadline_ms = 0;
    };

    // load and unload model instances
    // these functions are thread-safe
    int  load(const std::string & name);
    int  load(const std::string & name, const load_options & opts);
    // spawn one replica of a model; the body of the per-replica load path
    void load_replica(const std::string & name, int replica_id, const load_options & opts);
    void unload(const std::string & name);
    void unload_all();

    // a model started through the service API: the args of a `llama serve` invocation
    struct spawn_options {
        std::vector<std::string>           args; // server CLI args, without the program name
        std::string                        cwd;
        std::map<std::string, std::string> env; // only the variables of the arg table are forwarded
        std::string                        name;  // defaults to the model name derived from the args
        bool                               replace = false; // unload a running model of the same name first
        bool                               check_router_options = false;
    };

    // register the model and start it; returns its name
    // throws std::invalid_argument on a bad request, std::runtime_error when it cannot start (thread-safe)
    std::string spawn(const spawn_options & opts);

    // the output of a model, nullptr when nothing was spawned under this name yet (thread-safe)
    std::shared_ptr<server_log_ring> get_log_ring(const std::string & name);

    // called by the monitor for every log line of a child
    void on_child_log(const std::string & name, const std::string & line);

    struct update_status_args {
        server_model_status status;
        int exit_code = 0; // only valid if status == UNLOADED
        json loaded_info = nullptr;
        json progress = nullptr;
        std::optional<server_model_memory> memory = std::nullopt; // what the instance allocated, sent with READY
    };
    // update the status of one replica (thread-safe)
    // also send SSE notification to /models/sse endpoint
    void update_status(const std::string & name, int replica_id, const update_status_args & args);
    void update_download_progress(const std::string & name, const common_download_progress & progress, bool done, bool ok = true);

    // remove a cache model from disk and update the list (thread-safe)
    // note: only cache models can be removed; returns false if the model doesn't exist or is not a cache model
    bool remove(const std::string & name);

    // wait until no replica of the model is in a transient state (thread-safe)
    // note: predicate is called while holding the lock
    void wait(const std::string & name, std::function<bool(const instance_t &)> predicate);
    void wait(std::unique_lock<std::mutex> & lk, const std::string & name, std::function<bool(const instance_t &)> predicate);

    // ensure the model is in ready state (thread-safe)
    // return false if ready
    // otherwise, load the model and blocking wait until it's ready, then return true
    // if models_max is reached, the request waits in a queue until a slot frees up
    // out_replica: when non-null, the request targets this replica only; an owned-but-busy
    // replica is waited on locally instead of being rebalanced. on return it holds the replica
    // the request should use. -1 picks any replica (legacy path)
    // throws if the load fails, on --model-dupe-queue-timeout, or if should_stop fires while waiting
    // out_reserved, when set, reports that the chosen replica's req_count was already
    // incremented to hold the slot until the caller's proxy takes over. in_reserved_id is a
    // replica the caller already holds a reservation on; it is adopted, not double-counted
    bool ensure_model_ready(const std::string & name, const std::function<bool()> & should_stop = nullptr, int * out_replica = nullptr, bool * out_reserved = nullptr, int in_reserved_id = -1);

    // proxy an HTTP request to one replica of the model, replica_id -1 resolves to any ready one
    server_http_res_ptr proxy_request(const server_http_req & req, const std::string & method, const std::string & name, int replica_id, bool update_last_used, bool detached = false, bool reserved = false);
    // forward a websocket connection to the child, returns when either side closes
    void proxy_ws(const server_http_req & req, server_http_context::ws_conn & conn, const std::string & name, int replica_id, bool reserved = false);

    // drop a slot reserved by ensure_model_ready when the request never reaches the proxy
    void release_reserved(const std::string & name, int replica_id);

    // handle message sent from server_role::notify_to_router()
    // raw input must starts with CMD_CHILD_TO_ROUTER_STATE, followed by a JSON string
    // called from the monitor thread
    // payload per state:
    //     state = downloading -> payload = {url, downloaded, total}, or {result: "download_finished" | "download_failed"} to end it
    //     state = loading     -> payload = {} (TODO: add progress info)
    //     state = ready       -> payload = model_info (json) with a "memory" field, or {} if wakeup from sleeping
    //     state = sleeping    -> payload = {}
    //     state = measuring   -> payload = {result: "measured", min, max} or {result: "failed", error}
    void handle_child_state(const std::string & name, server_role_type role, int replica_id, const std::string & raw_input);

private:
    // end the download feed of an instance that pulls files while loading (thread-safe)
    void finish_instance_download(const std::string & name, bool ok);

    // one thread watching every child; keep last, the destructor joins the thread
    std::unique_ptr<server_monitor> monitor;
};

struct server_models_routes {
    common_params params;
    json ui_settings = json::object();     // Primary: new name
    std::atomic<bool> stopping = false;    // for graceful disconnecting SSE clients during shutdown
    server_models models;
    server_models_routes(const common_params & params, int argc, char ** argv)
            : params(params), models(params, argc, argv) {
        const std::string & cfg = this->params.ui_config_json;
        if (!cfg.empty()) {
            try {
                json json_settings = json::parse(cfg);
                ui_settings = json_settings;
            } catch (const std::exception & e) {
                LOG_ERR("%s: failed to parse UI config: %s\n", __func__, e.what());
                throw;
            }
        }
        init_routes();
    }

    void init_routes();
    // handlers using lambda function, so that they can capture `this` without `std::bind`
    server_http_context::handler_t get_router_props;
    server_http_context::handler_t get_router_metrics;
    server_http_context::handler_t proxy_get;
    server_http_context::handler_t proxy_post;
    server_http_context::ws_handler_t proxy_ws;

    server_http_context::handler_t get_router_models;
    server_http_context::handler_t post_router_models_load;
    server_http_context::handler_t post_router_models_unload;
    // management API
    server_http_context::handler_t get_router_models_sse;
    server_http_context::handler_t post_router_models;
    server_http_context::handler_t del_router_models;

    // router side handlers for the resumable streaming routes. each resolves the child that owns
    // a conversation through the conv_id -> model map, no probing or fan out
    server_http_context::handler_t router_stream_get;
    server_http_context::handler_t router_streams_lookup;
    server_http_context::handler_t router_stream_delete;
};

/**
 * A simple HTTP proxy that forwards requests to another server
 * and relays the responses back.
 */
struct server_http_proxy : server_http_res {
    std::function<void()> cleanup = nullptr;
    server_http_proxy(const std::string & method,
                      const std::string & scheme,
                      const std::string & host,
                      int port,
                      const std::string & path,
                      const std::map<std::string, std::string> & headers,
                      const std::string & body,
                      const std::map<std::string, uploaded_file> & files,
                      const std::function<bool()> should_stop,
                      int32_t timeout_read,
                      int32_t timeout_write,
                      const std::string & resolved_addr = "" // if set: connect to this address only, do not follow redirects
                      );
    ~server_http_proxy() {
        if (cleanup_pipes) {
            cleanup_pipes();
        }
        if (cleanup) {
            cleanup();
        }
    }
private:
    std::function<void()> cleanup_pipes = nullptr;
    std::thread thread;
    struct msg_t {
        std::map<std::string, std::string> headers;
        int status = 0;
        std::string data;
        std::string content_type;
    };
};

common_preset server_models_router_options(const common_preset & preset);

// the variables of this process environment that a spawn request forwards, see server_models::spawn()
std::map<std::string, std::string> server_models_spawn_env();
