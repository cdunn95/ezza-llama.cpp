#pragma once

#include "server-common.h"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// when to load and unload model instances: request queue (--models-max) and memory accounting (--models-memory-margin)
// see "Memory-based unloading" in the README

struct server_models;

// thrown when admission cannot be granted and the verdict is permanent for this request:
// eviction provably cannot free the deficit, retrying would park the request forever
struct server_admission_denied : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// a replica dormant for more than this is an eviction victim even below the warm floor
static constexpr int64_t SERVER_VICTIM_DORMANT_MS = 45 * 1000;

// a LOADING replica older than this does not count against the load cap: a wedged load
// ages out of the cap accounting instead of denying loads router-wide forever
static constexpr int64_t SERVER_LOAD_STALE_MS = 30 * 60 * 1000;

// one evictable replica, as seen by server_pick_victim_order()
struct victim_candidate_t {
    std::string key;       // replica key, label only
    int64_t     last_used;
    bool        ready_or_sleep;
    int         req_count;
    bool        stopping;
    bool        queued;    // a queue entry (name, rid) or (name, -1) wants it
    bool        owned;     // owner_hash non-empty
};

// spec eviction order: skip busy/not-ready/stopping/queued; class A (unowned) before
// class B (owned); LRU by last_used within each class. returns index, -1 when none
int server_pick_victim_order(const std::vector<victim_candidate_t> & candidates);

// a replica with no active request and no activity for longer than dormant_ms is dormant:
// it is an eviction victim even when the warm floor (effective dupe min) would shield it
bool server_replica_dormant(int64_t last_active, int req_count, int64_t now_ms, int64_t dormant_ms);

// true when the replica device holds memory on any of the deficit devices: a device list
// holds on every member card, an empty device is excluded
bool server_victim_device_holds(const std::string & rep_device, const std::vector<std::string> & devices);

// one queue entry, as seen by the victim-protection check
struct server_queue_entry_ref {
    std::string model_id;
    int         replica_id; // -1 = any replica
};

// true when a queue entry needs this replica: an exact (model, replica) entry, or a legacy
// any-replica (-1) entry of the model. an entry for another replica does not protect this one
bool server_queue_protected(const std::vector<server_queue_entry_ref> & queue, const std::string & model_id, int replica_id);

// key of a log throttle: digits are dropped. a refusal clause carries a live memory figure, so a
// key built from the raw text opens a new bucket every cycle and never throttles a repeat
std::string server_throttle_key(const std::string & text);

// destination of an additional replica: the preferred device when free and in the pool, else
// the first pool device that is free and accommodates the model, else the first free measurable
// one. "" when no pool device is eligible
std::string server_pool_device_select(
        const std::vector<std::string> & pool,
        const std::vector<std::string> & occupied,
        const std::string & preferred,
        const std::function<bool (const std::string &)> & accommodates,
        const std::function<bool (const std::string &)> & measurable);

// memory deficit of a load, bytes per device, empty when the footprint fits. rows are the
// measured device rows of the model (name -> footprint); a designated target_device is checked
// against the summed footprint projected on it, a device list member-wise, "" checks every row.
// available() yields INT64_MAX for a device that never reported
std::map<std::string, size_t> server_memory_deficit(
        const std::vector<std::pair<std::string, size_t>> & rows,
        const std::string & target_device,
        const std::function<int64_t (const std::string &)> & available,
        const std::function<int64_t (const std::string &)> & probe,
        int64_t margin);

// memory of a model instance per device, in bytes; from a measure child or from the running instance
struct server_model_memory {
    struct device_t {
        std::string kind;    // "device", "host" or "buffer_type"
        std::string name;    // ggml device name, "Host" for host memory
        size_t total   = 0;  // device memory, 0 unless kind == "device"
        size_t free    = 0;  // free device memory when this was measured, 0 unless kind == "device"
        size_t model   = 0;  // held by the instance, by kind of buffer
        size_t context = 0;
        size_t compute = 0;

        bool   is_device() const { return kind == "device"; }
        size_t self()      const { return model + context + compute; }
    };

    uint32_t n_ctx = 0; // context size this was measured at
    std::vector<device_t> devices;

    server_model_memory() = default;
    server_model_memory(uint32_t n_ctx, const std::vector<struct common_memory_breakdown_row> & rows);

    json to_json() const;
    static server_model_memory from_json(const json & j); // throws on a malformed input
};

// memory measurement state of a model
enum server_model_memory_status {
    SERVER_MODEL_MEMORY_UNMEASURED, // queued for a measure child
    SERVER_MODEL_MEMORY_MEASURING,  // its measure child is running
    SERVER_MODEL_MEMORY_MEASURED,
    SERVER_MODEL_MEMORY_FAILED,     // measure failed, no memory limit for this model
};

static std::string server_model_memory_status_to_string(server_model_memory_status status) {
    switch (status) {
        case SERVER_MODEL_MEMORY_UNMEASURED: return "unmeasured";
        case SERVER_MODEL_MEMORY_MEASURING:  return "measuring";
        case SERVER_MODEL_MEMORY_MEASURED:   return "measured";
        case SERVER_MODEL_MEMORY_FAILED:     return "failed";
        default:                             return "unknown";
    }
}

struct server_model_memory_info {
    server_model_memory_status status = SERVER_MODEL_MEMORY_UNMEASURED;
    int n_attempts = 0; // to limit the retries
    std::optional<server_model_memory> min       = std::nullopt; // at the smallest context --fit may pick
    std::optional<server_model_memory> max       = std::nullopt; // at the largest context --fit picks, a snapshot
    std::optional<server_model_memory> effective = std::nullopt; // what the running instance allocated, reset when it exits

    bool is_settled() const {
        return status == SERVER_MODEL_MEMORY_MEASURED || status == SERVER_MODEL_MEMORY_FAILED;
    }

    json to_json() const;
};

// functions taking lk need models.mutex held by lk
struct server_models_sched {
    server_models_sched(server_models & models) : models(models) {}

    // dormancy threshold for victim eligibility below the warm floor, tests may override
    int64_t victim_dormant_ms = SERVER_VICTIM_DORMANT_MS;

    // staleness window of the load cap, tests may override
    int64_t load_stale_ms = SERVER_LOAD_STALE_MS;

    //
    // request queue (--models-max)
    //

    bool has_capacity(std::unique_lock<std::mutex> & lk);

    // one replica that can be given up; empty name when none
    struct victim_t {
        std::string name;
        int         replica_id = -1;
        std::string owner_hash;
        bool empty() const { return name.empty(); }
    };
    victim_t pick_victim(std::unique_lock<std::mutex> & lk);

    // pick_victim restricted to replicas holding one of devices, for device-specific exhaustion
    victim_t pick_victim_devices(std::unique_lock<std::mutex> & lk, const std::vector<std::string> & devices);

    // pick_victim restricted to one model, for the last-resort eviction of place_replica:
    // an unrelated model's replica cannot resolve this requester's admission
    victim_t pick_victim_model(std::unique_lock<std::mutex> & lk, const std::string & model_id);

    // requests wanting the same (model, replica) share one entry, so they all need only one
    // slot and all get unblocked by the single load that entry performs. replica_id -1 is the
    // legacy any-replica entry, merged by model as before
    void join(std::unique_lock<std::mutex> & lk, const std::string & model_id, int replica_id);
    void leave(std::unique_lock<std::mutex> & lk, const std::string & model_id, int replica_id);
    bool queue_empty(std::unique_lock<std::mutex> & lk);

    // true if this (model, replica) entry is the model's earliest one not mid-attempt, and
    // the shared capacity and pool gates pass; a loading entry ahead does not block the claim
    bool try_claim(std::unique_lock<std::mutex> & lk, const std::string & model_id, int replica_id);

    // the attempt ended: loading clears on both outcomes; on success the entry is marked
    // landed so tick() stops counting its waiters as slot demand, the entry still protects
    // the model from victim picks until its waiters leave
    void claim_done(std::unique_lock<std::mutex> & lk, const std::string & model_id, int replica_id, bool ok);

    // evict idle models while queued requests outnumber the slots that are free or being freed
    // never blocks, so it is safe from any thread
    void tick(std::unique_lock<std::mutex> & lk);

    // true when any queue entry exists for this model (any replica)
    bool find_any(const std::string & model_id);

    // true when a queued waiter or an in-flight load holds this replica
    bool has_queue_entry(const std::string & model_id, int replica_id);

    //
    // loading a model
    //

    // true if loading (name, rid) now exceeds models_max or the memory margin.
    // out_constraint, when not null, gets a clause naming the constraint that refused the admission
    bool limits_exceeded(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id, bool verbose = true, std::string * out_constraint = nullptr);

    // one structured log line per failed admission decision, debug-gated: the queue calls this per tick
    void log_admission_failed(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id, const char * reason);

    // wait for the measure of name, then evict idle LRU replicas until it fits; call without models.mutex,
    // throws server_admission_denied when eviction provably cannot resolve the deficit
    void make_room(const std::string & name, int replica_id);

    // true when the projected footprint of name fits the device without eviction, for pool placement
    bool device_accommodates(const std::string & name, const std::string & device) const;

    // true when the device has a measured row or its free memory probes successfully
    bool device_measurable(const std::string & device) const;

    // commit/release the replica's memory estimate at the admission recheck: both are
    // idempotent, need models.mutex held by the caller
    void charge_admission(const std::string & name, int replica_id);
    void release_admission(const std::string & name, int replica_id);

    // true when held[] already counts this replica: need models.mutex held by the caller
    bool admission_charged(const std::string & name, int replica_id);

    // growth-delta reservation for the dynamic cache resize: adjust the key's in-flight host
    // charge, false when bytes <= 0; need models.mutex held by the caller, as for reserve()
    bool reserve_host_delta(const std::string & key, int64_t bytes);
    void release_host_delta(const std::string & key, int64_t bytes);

    // run fn under models.mutex: the claim gate commits admission state that needs the
    // admission mutex, which server_models keeps private
    void with_admission_lock(const std::function<void (std::unique_lock<std::mutex> &)> & fn);

    //
    // memory accounting (--models-memory-margin), the router resolves the dupe device names and
    // queries the memory of a pinned device that never reported
    // track what each instance holds, child reports only calibrate the rest: works for per-process (Metal) and system-wide (CUDA) free memory
    //

    bool memory_enabled() const;

    // queue a measure child for every model not measured yet
    void measure_unmeasured(std::unique_lock<std::mutex> & lk);

    // count a new replica at its min until it reports
    void on_spawned(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id);

    // memory: what the replica allocated, nullopt on wake up from sleep
    void on_ready(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id, const std::optional<server_model_memory> & memory);
    // a sleeping replica frees its model and context
    void on_sleeping(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id);
    void on_unloaded(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id);

    // stop the measure child and drop the queue, for shutdown
    void cancel_measurements(std::unique_lock<std::mutex> & lk);
    bool is_measuring(std::unique_lock<std::mutex> & lk);

    // called from the monitor thread, take models.mutex themselves
    void handle_measured(const std::string & name, const json & payload);
    void on_measure_exit(const std::string & name, const std::shared_ptr<server_subproc> & proc, int exit_code);

  private:
    struct entry_t {
        std::string model_id;
        int  replica_id; // -1 = any replica of model_id
        int  n_waiters;  // requests waiting for this entry
        bool loading;    // a load is claimed: the spawn is in flight, or the child is not ready yet
        bool landed = false; // a load landed for this entry: no further slot demand
        int64_t fail_ms = 0; // last failed attempt, the entry backs off for a short window
    };

    struct device_memory_t {
        int64_t total    = 0; // bytes
        int64_t external = 0; // bytes not tracked by the router: other processes, backend contexts
    };

    server_models & models;

    // requests waiting for a slot
    std::deque<entry_t> queue;

    // one measure child runs at a time
    std::deque<std::string> measure_queue;
    std::string measuring; // model whose measure child is running, empty when idle
    std::shared_ptr<server_subproc> measure_proc;

    std::map<std::string, device_memory_t> device_memory; // by device name, empty until the first child reports
    std::map<std::string, std::map<std::string, size_t>> held; // replica key -> device -> bytes counted for its replica
    std::map<std::string, size_t> host_inflight; // replica key -> host charge of an admission whose child has not allocated yet
    mutable std::set<std::string> projected_warned; // model#device pairs already warned about a projected estimate
    mutable bool probe_logged = false; // the first router-side device memory probe is logged once
    mutable std::set<std::string> probe_warned; // model#device pairs already warned about an unmeasurable device

    entry_t * find(const std::string & model_id, int replica_id);
    void check_lock(std::unique_lock<std::mutex> & lk);
    size_t count_running() const;
    size_t count_loading();

    // all below need models.mutex
    void enqueue_measure(const std::string & name, bool front = false);
    void measure_next();
    // update device_memory from a child report; reporter: the replica key that sent it, empty for a measure child
    void calibrate(const server_model_memory & mem, const std::string & reporter);
    // count the replica's memory (effective, else min); track_host adds the in-flight host charge
    void reserve(const std::string & name, int replica_id, bool track_host = true);
    void release(const std::string & name, int replica_id);
    // total - external - what the instances hold; exclude_key skips one replica's own charge;
    // "Host" returns real free DRAM minus the in-flight host charges
    int64_t available(const std::string & dev, const std::string & exclude_key = "") const;
    // free memory of a device that never reported, probed from the router, -1 when unknown
    int64_t probe_available(const std::string & dev) const;
    // true when the replica's designated device has no measured row and the probe fails
    bool probe_blocked(const std::string & name, int replica_id) const;
    // bytes missing per device to load the replica at its min, empty if it fits;
    // a replica with a designated device is checked against that device only, plus "Host"
    std::map<std::string, size_t> deficit(const std::string & name, int replica_id) const;
    // false when no running replica holds memory on a deficit device, so no eviction can free it;
    // exclude_key skips the subject replica's own claim-time charge
    bool eviction_can_resolve(const std::map<std::string, size_t> & missing, const std::string & exclude_key = "") const;
    // true when a pool replica has a free pool device that accommodates it: the admission
    // decision for such a replica follows the destination, not the unplaced state
    bool pool_destination_available(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id);
};
