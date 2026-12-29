#include "server-models-sched.h"
#include "server-models.h"

#include "fit.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>

static constexpr int MEASURE_TIMEOUT = 300; // seconds, then the measure child is killed
static constexpr int64_t CLAIM_BACKOFF_MS = 1000; // a failed attempt backs off this long

std::string server_throttle_key(const std::string & text) {
    std::string key;
    key.reserve(text.size());
    for (const char c : text) {
        if (c < '0' || c > '9') {
            key += c;
        }
    }
    return key;
}

// real free host DRAM at admission time, -1 when /proc/meminfo is unreadable
static int64_t host_free_bytes() {
    FILE * f = std::fopen("/proc/meminfo", "r");
    if (f == nullptr) {
        return -1;
    }
    char line[256];
    int64_t kb = -1;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::sscanf(line, "MemAvailable: %" PRId64 " kB", &kb) == 1) {
            break;
        }
    }
    std::fclose(f);
    return kb < 0 ? -1 : kb * 1024;
}

// the effective --cache-ram of a model: a rendered preset argument wins over the router
// global, the order the child parse resolves in
static int64_t model_cache_mib(const std::vector<std::string> & args, int64_t global_mib) {
    for (size_t i = 0; i + 1 < args.size(); i++) {
        if (args[i] == "--cache-ram") {
            return std::strtoll(args[i + 1].c_str(), nullptr, 10);
        }
    }
    return global_mib;
}

// the host footprint of one replica: its measured host row plus its share of the divided
// cache budget, computed independently so a device-resident model still pays the cache.
// The spawn divisor counts the new replica itself, so a candidate is charged against
// live slots + 1
static int64_t host_charge_of(const std::optional<server_model_memory> & min,
        const std::vector<std::string> & args, int64_t global_cache_mib, size_t live_slots) {
    if (!min) {
        return 0;
    }
    int64_t self = 0;
    for (const auto & d : min->devices) {
        if (d.kind == "host") {
            self = (int64_t) d.self();
        }
    }
    if (self < 0) {
        self = 0;
    }
    const int64_t mib = model_cache_mib(args, global_cache_mib);
    if (mib > 0) {
        self += (int64_t) mib * 1024 * 1024 / ((int64_t) live_slots + 1);
    }
    return self;
}

// true when the model pays a host charge and MemAvailable is unreadable: new admissions of
// such a model are deferred until the accounting recovers, fail-closed
static bool host_accounting_unavailable(const std::optional<server_model_memory> & min,
        const std::vector<std::string> & args, int64_t global_cache_mib, size_t live_slots) {
    return host_free_bytes() < 0 && host_charge_of(min, args, global_cache_mib, live_slots) > 0;
}

//
// server_model_memory
//

server_model_memory::server_model_memory(uint32_t n_ctx, const std::vector<common_memory_breakdown_row> & rows) : n_ctx(n_ctx) {
    for (const auto & row : rows) {
        device_t d;
        switch (row.kind) {
            case common_memory_breakdown_row::DEVICE:      d.kind = "device";      break;
            case common_memory_breakdown_row::HOST:        d.kind = "host";        break;
            case common_memory_breakdown_row::BUFFER_TYPE: d.kind = "buffer_type"; break;
        }
        d.name    = row.name;
        d.total   = row.total;
        d.free    = row.free;
        d.model   = row.model;
        d.context = row.context;
        d.compute = row.compute;
        devices.push_back(std::move(d));
    }
}

json server_model_memory::to_json() const {
    json devs = json::array();
    for (const auto & d : devices) {
        json jd = {
            {"kind",    d.kind},
            {"name",    d.name},
            {"model",   d.model},
            {"context", d.context},
            {"compute", d.compute},
        };
        if (d.is_device()) {
            jd["total"] = d.total;
            jd["free"]  = d.free;
        }
        devs.push_back(std::move(jd));
    }
    return {
        {"n_ctx",   n_ctx},
        {"devices", devs},
    };
}

server_model_memory server_model_memory::from_json(const json & j) {
    server_model_memory mem;
    mem.n_ctx = j.at("n_ctx").get<uint32_t>();
    for (const auto & jd : j.at("devices")) {
        device_t d;
        d.kind    = jd.at("kind").get<std::string>();
        d.name    = jd.at("name").get<std::string>();
        d.total   = json_value(jd, "total", (size_t) 0);
        d.free    = json_value(jd, "free",  (size_t) 0);
        d.model   = jd.at("model").get<size_t>();
        d.context = jd.at("context").get<size_t>();
        d.compute = jd.at("compute").get<size_t>();
        mem.devices.push_back(std::move(d));
    }
    return mem;
}

json server_model_memory_info::to_json() const {
    return {
        {"status",    server_model_memory_status_to_string(status)},
        {"min",       min       ? min->to_json()       : json(nullptr)},
        {"max",       max       ? max->to_json()       : json(nullptr)},
        {"effective", effective ? effective->to_json() : json(nullptr)},
    };
}

//
// request queue
//

bool server_models_sched::has_capacity(std::unique_lock<std::mutex> & lk) {
    check_lock(lk);
    return models.base_params.models_max <= 0
        || count_running() < (size_t) models.base_params.models_max;
}

server_models_sched::victim_t server_models_sched::pick_victim(std::unique_lock<std::mutex> & lk) {
    check_lock(lk);
    std::vector<victim_candidate_t> candidates;
    std::vector<std::pair<std::string, int>> keys; // parallel to candidates
    std::vector<server_queue_entry_ref> q;
    q.reserve(queue.size());
    for (const auto & e : queue) {
        q.push_back({ e.model_id, e.replica_id });
    }
    const int64_t now_ms = ggml_time_ms();
    for (const auto & m : models.mapping) {
        // below the warm floor only a dormant replica is evictable
        const int dupe_min = m.second.effective_dupe_min(models.base_params.model_dupe_min);
        size_t n_running = 0;
        for (const auto & rep : m.second.replicas) {
            if (rep.is_running()) {
                n_running++;
            }
        }
        const bool above_floor = (int) n_running > dupe_min;
        for (const auto & rep : m.second.replicas) {
            if (!above_floor && !server_replica_dormant(rep.last_active, rep.req_count, now_ms, victim_dormant_ms)) {
                continue;
            }
            candidates.push_back(victim_candidate_t {
                /* key           */ server_replica_key(m.first, rep.id),
                /* last_used     */ rep.last_used,
                /* ready_or_sleep*/ rep.is_ready_or_sleep(),
                /* req_count     */ rep.req_count,
                /* stopping      */ models.stopping_models.count(server_replica_key(m.first, rep.id)) > 0,
                /* queued        */ server_queue_protected(q, m.first, rep.id),
                /* owned         */ !rep.owner_hash.empty(),
            });
            keys.emplace_back(m.first, rep.id);
        }
    }
    const int idx = server_pick_victim_order(candidates);
    if (idx < 0) {
        return {};
    }
    auto it = models.mapping.find(keys[idx].first);
    return victim_t { keys[idx].first, keys[idx].second, it->second.replicas[keys[idx].second].owner_hash };
}

// device-restricted variant: victims must hold one of `devices`, below the warm floor
// only a dormant replica qualifies
server_models_sched::victim_t server_models_sched::pick_victim_devices(std::unique_lock<std::mutex> & lk, const std::vector<std::string> & devices) {
    check_lock(lk);
    std::vector<victim_candidate_t> candidates;
    std::vector<std::pair<std::string, int>> keys; // parallel to candidates
    std::vector<server_queue_entry_ref> q;
    q.reserve(queue.size());
    for (const auto & e : queue) {
        q.push_back({ e.model_id, e.replica_id });
    }
    const int64_t now_ms = ggml_time_ms();
    for (const auto & m : models.mapping) {
        // below the warm floor only a dormant replica is evictable
        const int dupe_min = m.second.effective_dupe_min(models.base_params.model_dupe_min);
        size_t n_running = 0;
        for (const auto & rep : m.second.replicas) {
            if (rep.is_running()) {
                n_running++;
            }
        }
        const bool above_floor = (int) n_running > dupe_min;
        for (const auto & rep : m.second.replicas) {
            if (!rep.is_running() || !server_victim_device_holds(rep.device, devices)) {
                continue;
            }
            if (!above_floor && !server_replica_dormant(rep.last_active, rep.req_count, now_ms, victim_dormant_ms)) {
                continue;
            }
            candidates.push_back(victim_candidate_t {
                /* key           */ server_replica_key(m.first, rep.id),
                /* last_used     */ rep.last_used,
                /* ready_or_sleep*/ rep.is_ready_or_sleep(),
                /* req_count     */ rep.req_count,
                /* stopping      */ models.stopping_models.count(server_replica_key(m.first, rep.id)) > 0,
                /* queued        */ server_queue_protected(q, m.first, rep.id),
                /* owned         */ !rep.owner_hash.empty(),
            });
            keys.emplace_back(m.first, rep.id);
        }
    }
    const int idx = server_pick_victim_order(candidates);
    if (idx < 0) {
        return {};
    }
    auto it = models.mapping.find(keys[idx].first);
    return victim_t { keys[idx].first, keys[idx].second, it->second.replicas[keys[idx].second].owner_hash };
}

// model-restricted variant: only replicas of model_id are candidates, same filters and
// ownership-aware LRU order as pick_victim
server_models_sched::victim_t server_models_sched::pick_victim_model(std::unique_lock<std::mutex> & lk, const std::string & model_id) {
    check_lock(lk);
    auto mit = models.mapping.find(model_id);
    if (mit == models.mapping.end()) {
        return {};
    }
    // below the warm floor only a dormant replica is evictable
    const int dupe_min = mit->second.effective_dupe_min(models.base_params.model_dupe_min);
    size_t n_running = 0;
    for (const auto & rep : mit->second.replicas) {
        if (rep.is_running()) {
            n_running++;
        }
    }
    const bool above_floor = (int) n_running > dupe_min;
    const int64_t now_ms = ggml_time_ms();
    std::vector<victim_candidate_t> candidates;
    std::vector<int> ids; // parallel to candidates
    std::vector<server_queue_entry_ref> q;
    q.reserve(queue.size());
    for (const auto & e : queue) {
        q.push_back({ e.model_id, e.replica_id });
    }
    for (const auto & rep : mit->second.replicas) {
        if (!above_floor && !server_replica_dormant(rep.last_active, rep.req_count, now_ms, victim_dormant_ms)) {
            continue;
        }
        candidates.push_back(victim_candidate_t {
            /* key           */ server_replica_key(model_id, rep.id),
            /* last_used     */ rep.last_used,
            /* ready_or_sleep*/ rep.is_ready_or_sleep(),
            /* req_count     */ rep.req_count,
            /* stopping      */ models.stopping_models.count(server_replica_key(model_id, rep.id)) > 0,
            /* queued        */ server_queue_protected(q, model_id, rep.id),
            /* owned         */ !rep.owner_hash.empty(),
        });
        ids.push_back(rep.id);
    }
    const int idx = server_pick_victim_order(candidates);
    if (idx < 0) {
        return {};
    }
    return victim_t { model_id, ids[idx], mit->second.replicas[ids[idx]].owner_hash };
}

void server_models_sched::join(std::unique_lock<std::mutex> & lk, const std::string & model_id, int replica_id) {
    check_lock(lk);
    if (entry_t * e = find(model_id, replica_id)) {
        e->n_waiters++;
        SRV_INF("request for name=%s replica=%d joined the queue, %d waiting\n", model_id.c_str(), replica_id, e->n_waiters);
        return;
    }
    queue.push_back({ model_id, replica_id, 1, false });
    SRV_INF("request for name=%s replica=%d queued at position %zu\n",
            model_id.c_str(), replica_id, queue.size());
}

void server_models_sched::leave(std::unique_lock<std::mutex> & lk, const std::string & model_id, int replica_id) {
    check_lock(lk);
    for (auto it = queue.begin(); it != queue.end(); ++it) {
        if (it->model_id == model_id && it->replica_id == replica_id) {
            if (--it->n_waiters <= 0) {
                queue.erase(it); // last one waiting for this entry went away
            }
            return;
        }
    }
}

bool server_models_sched::queue_empty(std::unique_lock<std::mutex> & lk) {
    check_lock(lk);
    return queue.empty();
}

bool server_models_sched::try_claim(std::unique_lock<std::mutex> & lk, const std::string & model_id, int replica_id) {
    check_lock(lk);
    // the earliest entry of this model that is not mid-attempt claims: a loading entry ahead
    // is a spawn in flight and must not hold up the next waiter, entries of other models gate
    // nothing here, the shared capacity checks below apply to every claim
    entry_t * target = nullptr;
    for (auto & e : queue) {
        if (e.model_id == model_id && !e.loading) {
            target = &e;
            break;
        }
    }
    // a denied claim is logged at most once per 2 s per (model, replica, reason) so a blocked
    // wave stays attributable without spamming the 200 ms retry cycle; callers hold the lock
    auto deny = [&](const char * reason) {
        static std::map<std::string, int64_t> deny_ts;
        int64_t now = ggml_time_ms();
        std::string key = model_id + "#" + std::to_string(replica_id) + server_throttle_key(reason);
        if (now - deny_ts[key] > 2000) {
            deny_ts[key] = now;
            SRV_INF("claim refused model=%s rid=%d reason=%s\n", model_id.c_str(), replica_id, reason);
        }
        return false;
    };
    if (target == nullptr || target->replica_id != replica_id) {
        return deny(target == nullptr ? "no-entry" : "entry-mismatch");
    }
    // a failed attempt backs off: post-claim failures (port, spawn, placement) throw out
    // of load_replica and the retry cycle would otherwise re-claim with no wait between
    if (target->fail_ms && ggml_time_ms() - target->fail_ms < CLAIM_BACKOFF_MS) {
        return deny("backoff");
    }
    if (!has_capacity(lk)) {
        return deny("capacity");
    }
    // the load cap counts LOADING replicas router-wide within the staleness window, startup
    // children included; a wedged load ages out of the count, a denied claim keeps its queue
    // entry, the retry cycle re-arms it when a load completes
    if (models.base_params.max_concurrent_loads > 0
            && count_loading() >= (size_t) models.base_params.max_concurrent_loads) {
        return deny("load-cap");
    }

    // claim-time commitment: a concrete claim reserves its pool destination (or replica 0's
    // preset device) in this same lock hold, so the gates below check the real destination
    // and every later admission sees the device occupied before try_claim returns
    std::string claim_dev;
    std::string claim_prev;
    bool        claim_prev_set = false;
    auto mit = models.mapping.find(model_id);
    if (replica_id >= 0 && mit != models.mapping.end() && replica_id < (int) mit->second.replicas.size()) {
        auto & inst = mit->second;
        auto & rep  = inst.replicas[replica_id];
        if (rep.status == SERVER_MODEL_STATUS_UNLOADED) {
            if (replica_id > 0 && !inst.meta.dupe_devices.empty()) {
                std::vector<std::string> occupied;
                for (const auto & [other_name, other] : models.mapping) {
                    for (const auto & r : other.replicas) {
                        if (r.is_running() && !r.device.empty()) {
                            // a device list occupies every member card
                            for (const auto & dev : string_split<std::string>(r.device, ',')) {
                                occupied.push_back(dev);
                            }
                        }
                    }
                }
                for (const auto & [dev, key] : models.device_reservations) {
                    occupied.push_back(dev);
                }
                const std::string placed = server_pool_device_select(inst.meta.dupe_devices, occupied, rep.device,
                        [&](const std::string & dev) { return device_accommodates(model_id, dev); },
                        [&](const std::string & dev) { return device_measurable(dev); });
                if (!placed.empty()) {
                    claim_prev      = rep.device;
                    claim_prev_set  = true;
                    rep.device      = placed;
                    claim_dev       = placed;
                    models.device_reservations[placed] = server_replica_key(model_id, replica_id);
                }
            } else if (replica_id == 0 && !rep.device.empty()) {
                // replica 0's preset device is spoken for with the claim, pool placement skips it
                claim_dev      = rep.device;
                models.device_reservations[claim_dev] = server_replica_key(model_id, replica_id);
            }
        }
    }

    auto undo_claim = [&]() {
        if (!claim_dev.empty()) {
            models.device_reservations.erase(claim_dev);
            if (claim_prev_set) {
                mit->second.replicas[replica_id].device = claim_prev;
            }
        }
    };
    std::string constraint;
    // a charge this call installs is undone on the throw path; one that predates it belongs to
    // an earlier admission and must survive the rollback
    const bool charge_mine = replica_id >= 0 && held.count(server_replica_key(model_id, replica_id)) == 0;
    try {
        const bool exceeded = limits_exceeded(lk, model_id, replica_id, /* verbose */ false, &constraint);
        if (exceeded) {
            // a pool replica may be admitted on a free eligible destination: its admissibility
            // follows the destination device, not the unplaced state
            if (!pool_destination_available(lk, model_id, replica_id) && pick_victim(lk).empty()) {
                // the claim is denied: nothing it committed may stay behind
                const std::string reason = constraint.empty() ? std::string("memory-pool") : "memory-pool: " + constraint;
                undo_claim();
                return deny(reason.c_str());
            }
        }
        // the memory estimate is committed with the claim, after the gates: an unmeasured model
        // skips the charge with a warning, an unmeasurable device was refused above
        if (replica_id >= 0) {
            charge_admission(model_id, replica_id);
        }
    } catch (...) {
        // an exception must not leave the claim-time commitment behind
        undo_claim();
        if (charge_mine) {
            release(model_id, replica_id);
        }
        throw;
    }
    target->loading = true;
    return true;
}

void server_models_sched::claim_done(std::unique_lock<std::mutex> & lk, const std::string & model_id, int replica_id, bool ok) {
    check_lock(lk);
    for (auto it = queue.begin(); it != queue.end(); ++it) {
        if (it->model_id == model_id && it->replica_id == replica_id) {
            // a landed rid spawn holds the claim until tick sees the child ready or down,
            // so later rids skip past it; a failed attempt frees it for a retry after the
            // backoff window
            it->landed  = it->landed || ok;
            it->loading = ok && replica_id >= 0;
            it->fail_ms = ok ? 0 : ggml_time_ms();
            if (!ok && replica_id >= 0) {
                // the attempt was abandoned: release the claim-time commitment, both
                // releases are idempotent with a load guard that may have run already
                release(model_id, replica_id);
                for (auto rit = models.device_reservations.begin(); rit != models.device_reservations.end();) {
                    if (rit->second == server_replica_key(model_id, replica_id)) {
                        rit = models.device_reservations.erase(rit);
                    } else {
                        ++rit;
                    }
                }
            }
            return;
        }
    }
}

void server_models_sched::tick(std::unique_lock<std::mutex> & lk) {
    check_lock(lk);
    if (models.base_params.models_max <= 0 || queue.empty()) {
        return;
    }
    int n_running  = 0;
    int n_stopping = 0;
    for (const auto & m : models.mapping) {
        for (const auto & rep : m.second.replicas) {
            if (rep.is_running()) {
                n_running++;
                if (models.stopping_models.count(server_replica_key(m.first, rep.id))) {
                    n_stopping++;
                }
            }
        }
    }
    int n_needed  = 0;
    int n_claimed = 0; // claimed the slot, but load() has not spawned yet
    for (auto & e : queue) {
        // an entry whose replica is already up only waits for it to go idle, no slot needed
        auto it = models.mapping.find(e.model_id);
        const replica_t * rep = nullptr;
        if (it != models.mapping.end() && e.replica_id >= 0 && e.replica_id < (int) it->second.replicas.size()) {
            rep = &it->second.replicas[e.replica_id];
        }
        if (e.replica_id >= 0 && !rep && (e.loading || e.landed)) {
            // the model left the mapping or its replica is gone: treat it as a child death,
            // a stale claim must not block or deflate the free slots forever
            e.loading = false;
            e.landed  = false;
            continue;
        }
        if (rep && e.landed && e.loading && (!rep->is_running() || rep->is_ready_or_sleep())) {
            e.loading = false; // the child reached ready or ended: release the claim hold
        }
        if (rep && rep->is_ready_or_sleep()) {
            continue;
        }
        if (e.landed) {
            continue; // a load landed for this entry: no further slot demand from its waiters
        }
        if (!e.loading) {
            n_needed++;
            continue;
        }
        if (!rep || !rep->is_running()) {
            n_claimed++;
        }
    }
    int n_free = models.base_params.models_max - n_running + n_stopping - n_claimed;
    // n_free can go negative while a claimed load spawns: never evict without a real need
    while (n_needed > 0 && n_free < n_needed) {
        victim_t victim = pick_victim(lk);
        if (victim.empty()) {
            return; // all remaining replicas are busy, wait for a request to end
        }
        models.evict_replica(victim.name, victim.replica_id, victim.owner_hash);
        n_free++;
    }
}

bool server_models_sched::has_queue_entry(const std::string & model_id, int replica_id) {
    return find(model_id, replica_id) != nullptr;
}

server_models_sched::entry_t * server_models_sched::find(const std::string & model_id, int replica_id) {
    for (auto & e : queue) {
        if (e.model_id == model_id && e.replica_id == replica_id) {
            return &e;
        }
    }
    return nullptr;
}

bool server_models_sched::find_any(const std::string & model_id) {
    for (const auto & e : queue) {
        if (e.model_id == model_id) {
            return true;
        }
    }
    return false;
}

void server_models_sched::check_lock(std::unique_lock<std::mutex> & lk) {
    GGML_ASSERT(lk.owns_lock() && lk.mutex() == &models.mutex);
}

size_t server_models_sched::count_running() const {
    size_t count = 0;
    for (const auto & m : models.mapping) {
        for (const auto & rep : m.second.replicas) {
            if (rep.is_running()) {
                count++;
            }
        }
    }
    return count;
}

size_t server_models_sched::count_loading() {
    const int64_t now_ms = ggml_time_ms();
    size_t count = 0;
    for (const auto & m : models.mapping) {
        for (const auto & rep : m.second.replicas) {
            // last_active is stamped when the load starts and nothing refreshes it while
            // LOADING: a load wedged past the window ages out of the cap accounting
            if (rep.status == SERVER_MODEL_STATUS_LOADING
                    && now_ms - rep.last_active <= load_stale_ms) {
                count++;
            }
        }
    }
    return count;
}

//
// loading a model
//

static std::string admission_mib(int64_t bytes) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%" PRId64 "MiB", bytes / (1024 * 1024));
    return std::string(buf);
}

// logging only: dump the accounting state behind a failed admission decision
void server_models_sched::log_admission_failed(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id, const char * reason) {
    check_lock(lk);
    // the queue calls this every tick: build nothing unless debug logging is on
    if (LOG_LEVEL_DEBUG > common_log_get_verbosity_thold()) {
        return;
    }
    auto it = models.mapping.find(name);
    std::string device = "-";
    if (it != models.mapping.end() && replica_id >= 0 && replica_id < (int) it->second.replicas.size()
            && !it->second.replicas[replica_id].device.empty()) {
        device = it->second.replicas[replica_id].device;
    }
    int n_loading = 0, n_sleeping = 0, n_stopping = 0;
    for (const auto & m : models.mapping) {
        for (const auto & rep : m.second.replicas) {
            if (!rep.is_running()) {
                continue;
            }
            if (rep.status == SERVER_MODEL_STATUS_LOADING) {
                n_loading++;
            } else if (rep.status == SERVER_MODEL_STATUS_SLEEPING) {
                n_sleeping++;
            }
            if (models.stopping_models.count(server_replica_key(m.first, rep.id))) {
                n_stopping++;
            }
        }
    }
    std::string mem;
    const auto missing = deficit(name, replica_id);
    if (it != models.mapping.end() && it->second.memory.min) {
        for (const auto & d : it->second.memory.min->devices) {
            if (!d.is_device() || d.total == 0 || device_memory.find(d.name) == device_memory.end()) {
                continue;
            }
            std::string held_list;
            for (const auto & [key, devs] : held) {
                auto h = devs.find(d.name);
                if (h != devs.end()) {
                    held_list += (held_list.empty() ? "" : ",") + key + "=" + admission_mib(h->second);
                }
            }
            auto dmi = device_memory.find(d.name);
            const int64_t margin = (int64_t) models.base_params.models_memory_margin * 1024 * 1024;
            mem += (mem.empty() ? "" : " ") + d.name
                + ":total="        + admission_mib(dmi->second.total)
                + ":external="     + admission_mib(dmi->second.external)
                + ":held=["        + (held_list.empty() ? std::string("none") : held_list) + "]"
                + ":available="    + admission_mib(available(d.name))
                + ":estimate="     + admission_mib(d.self())
                + ":margin="       + admission_mib(margin)
                + ":deficit="      + admission_mib(missing.count(d.name) ? (int64_t) missing.at(d.name) : 0);
        }
    }
    // the loop above skips the host row, the host deficit has no device row to render on
    if (it != models.mapping.end() && it->second.memory.min) {
        const size_t live_slots = count_running();
        const int64_t cache_mib = model_cache_mib(it->second.meta.args, models.base_params.cache_ram_mib);
        // the divisor host_charge_of() uses, so the split adds up to the charge
        const int64_t cache_bytes = cache_mib > 0 ? cache_mib * 1024 * 1024 / ((int64_t) live_slots + 1) : 0;
        const int64_t hcharge = host_charge_of(it->second.memory.min, it->second.meta.args,
                models.base_params.cache_ram_mib, live_slots);
        const int64_t havail  = available("Host", server_replica_key(name, replica_id));
        const int64_t hmargin = (int64_t) models.base_params.models_memory_margin * 1024 * 1024;
        mem += (mem.empty() ? std::string() : std::string(" ")) + "Host"
            + ":charge="    + admission_mib(hcharge)
            + ":cache="     + admission_mib(cache_bytes)
            + ":available=" + (havail == INT64_MAX ? std::string("unmeasured") : admission_mib(havail))
            + ":margin="    + admission_mib(hmargin)
            + ":deficit="   + admission_mib(missing.count("Host") ? (int64_t) missing.at("Host") : 0);
    }
    const auto victim = pick_victim(lk);
    SRV_DBG("admission_failed model=%s replica=%d target_device=%s reason=%s capacity_ok=%s models_max=%d running=%zu loading=%d sleeping=%d stopping=%d memory[%s] victim=%s resolves=%s\n",
        name.c_str(), replica_id, device.c_str(), reason, has_capacity(lk) ? "yes" : "no",
        models.base_params.models_max, count_running(), n_loading, n_sleeping, n_stopping,
        mem.empty() ? "n/a" : mem.c_str(),
        victim.empty() ? "none" : server_replica_key(victim.name, victim.replica_id).c_str(),
        victim.empty() ? "none" : reason);
}

bool server_models_sched::limits_exceeded(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id, bool verbose, std::string * out_constraint) {
    if (!has_capacity(lk)) {
        log_admission_failed(lk, name, replica_id, "capacity");
        if (out_constraint) {
            *out_constraint = string_format("the model count limit is reached, models_max=%d", models.base_params.models_max);
        }
        return true;
    }
    if (memory_enabled() && probe_blocked(name, replica_id)) {
        // a failed memory query must not assert capacity: refuse the admission
        const auto & rep = models.mapping[name].replicas[replica_id];
        if (probe_warned.insert(name + "#" + rep.device).second) {
            SRV_WRN("model name=%s: the memory of device %s cannot be measured, admission is refused\n",
                    name.c_str(), rep.device.c_str());
        }
        log_admission_failed(lk, name, replica_id, "memory");
        if (out_constraint) {
            *out_constraint = string_format("the memory of device %s cannot be measured", rep.device.c_str());
        }
        return true;
    }
    auto lit = models.mapping.find(name);
    if (memory_enabled() && lit != models.mapping.end()
            && host_accounting_unavailable(lit->second.memory.min, lit->second.meta.args,
                    models.base_params.cache_ram_mib, count_running())) {
        if (probe_warned.insert(name + "#host-accounting").second) {
            SRV_WRN("model name=%s: host memory accounting is unavailable, admission is deferred until it recovers\n",
                    name.c_str());
        }
        log_admission_failed(lk, name, replica_id, "host-accounting");
        if (out_constraint) {
            *out_constraint = "host memory accounting is unavailable";
        }
        return true;
    }
    const auto missing = deficit(name, replica_id);
    if (missing.empty()) {
        return false;
    }
    bool any_running = false;
    for (const auto & m : models.mapping) {
        for (const auto & rep : m.second.replicas) {
            if (rep.is_running()) {
                any_running = true;
                break;
            }
        }
        if (any_running) {
            break;
        }
    }
    // a host deficit is never bypassed with nothing running: no eviction victim exists and
    // the charge cannot fit even with all replicas evicted, a permanent denial. with
    // something running the queue and the eviction resolve it as usual
    if (!any_running && missing.count("Host") > 0) {
        log_admission_failed(lk, name, replica_id, "memory");
        throw server_admission_denied(string_format(
                "model '%s' replica %d is short on host memory with nothing loaded, eviction cannot free it, "
                "free host memory or lower the cache budget, then retry",
                name.c_str(), replica_id));
    }
    for (const auto & [dev, bytes] : missing) {
        if (!verbose) {
            break;
        }
        if (any_running) {
            SRV_DBG("model name=%s is short by %zu MiB on %s\n", name.c_str(), bytes / (1024 * 1024), dev.c_str());
        } else {
            // nothing to unload: min is pessimistic, let --fit in the instance try
            // (device deficits only, the host deficit is denied above)
            SRV_WRN("model name=%s is projected to be short by %zu MiB on %s with nothing else loaded, loading anyway\n",
                name.c_str(), bytes / (1024 * 1024), dev.c_str());
        }
    }
    if (!any_running) {
        return false;
    }
    log_admission_failed(lk, name, replica_id, "memory");
    if (out_constraint) {
        std::string short_by;
        for (const auto & [dev, bytes] : missing) {
            // a deficit under 1 MiB would round down to 0MiB
            const std::string qty = bytes < (size_t) 1024 * 1024 ? string_format("%zu bytes", bytes) : admission_mib((int64_t) bytes);
            short_by += (short_by.empty() ? "" : ", ") + qty + " on " + dev;
        }
        *out_constraint = "memory is short by " + short_by;
    }
    return true;
}

void server_models_sched::make_room(const std::string & name, int replica_id) {
    // the measure result decides what to unload, the host check needs the host row too
    {
        std::unique_lock<std::mutex> lk(models.mutex);
        enqueue_measure(name, /* front */ true);
        auto measured = [this, &name]() {
            auto it = models.mapping.find(name);
            return it == models.mapping.end() || it->second.memory.is_settled();
        };
        if (!measured()) {
            SRV_INF("waiting for the memory measurement of model name=%s\n", name.c_str());
            models.cv.wait(lk, measured);
        }
    }

    while (true) {
        victim_t victim;
        {
            std::unique_lock<std::mutex> lk(models.mutex);
            if (!limits_exceeded(lk, name, replica_id)) {
                return;
            }
            // an unmeasurable designated device cannot be resolved by eviction
            if (memory_enabled() && probe_blocked(name, replica_id)) {
                return;
            }
            // host accounting down: limits_exceeded defers the admission, evicting cannot help
            auto mit = models.mapping.find(name);
            if (memory_enabled() && mit != models.mapping.end()
                    && host_accounting_unavailable(mit->second.memory.min, mit->second.meta.args,
                            models.base_params.cache_ram_mib, count_running())) {
                return;
            }
            const auto missing = deficit(name, replica_id);
            // evicting replicas that hold nothing on the deficit devices cannot free the memory
            if (has_capacity(lk) && !missing.empty() && !eviction_can_resolve(missing, server_replica_key(name, replica_id))) {
                SRV_INF("replica %s is short on its designated device and no running replica holds memory there, not evicting\n",
                        server_replica_key(name, replica_id).c_str());
                // the verdict is permanent: eviction cannot free the deficit, so fail the
                // request instead of letting it park and retry forever
                throw server_admission_denied(string_format(
                        "model '%s' replica %d is short on its designated device and no running replica holds memory there, "
                        "eviction cannot free it, free memory on that device or unload a model there, then retry",
                        name.c_str(), replica_id));
            }
            if (missing.empty()) {
                // global instance-count exhaustion: the established global LRU victim
                victim = pick_victim(lk);
            } else if (missing.count("Host") > 0) {
                // a host DRAM deficit is freed by any replica's cache: the global LRU victim
                victim = pick_victim(lk);
            } else {
                // device-specific memory exhaustion: only a replica holding memory on a deficit
                // device can resolve it, unrelated models are not evicted for it
                std::vector<std::string> deficit_devices;
                for (const auto & [dev, bytes] : missing) {
                    deficit_devices.push_back(dev);
                }
                victim = pick_victim_devices(lk, deficit_devices);
            }
        }
        if (victim.empty()) {
            return; // every running replica is busy, load() reports the limit
        }
        SRV_INF("limits reached, evicting LRU replica %s\n", server_replica_key(victim.name, victim.replica_id).c_str());
        models.evict_replica(victim.name, victim.replica_id, victim.owner_hash);
        // wait for the evicted replica to exit
        {
            std::unique_lock<std::mutex> lk(models.mutex);
            models.cv.wait(lk, [this, &victim]() {
                auto it = models.mapping.find(victim.name);
                return it == models.mapping.end()
                    || !it->second.replicas[victim.replica_id].is_running();
            });
        }
    }
}

//
// memory accounting
//

bool server_models_sched::memory_enabled() const {
    return models.base_params.models_memory_margin > 0;
}

void server_models_sched::measure_unmeasured(std::unique_lock<std::mutex> & lk) {
    check_lock(lk);
    for (const auto & [name, inst] : models.mapping) {
        enqueue_measure(name);
    }
}

void server_models_sched::on_spawned(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id) {
    check_lock(lk);
    // do not refresh the host charge: the subject now counts as LOADING, a refresh would
    // divide by live slots + 1 with it already inside and shrink the spawn-recheck reservation
    reserve(name, replica_id, /* track_host */ false);
}

void server_models_sched::on_ready(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id, const std::optional<server_model_memory> & memory) {
    check_lock(lk);
    if (!memory_enabled()) {
        // the in-flight host charge must still clear: MemAvailable now covers the child
        release(name, replica_id);
        return;
    }
    auto it = models.mapping.find(name);
    if (it == models.mapping.end()) {
        release(name, replica_id);
        return;
    }
    if (!memory.has_value()) {
        reserve(name, replica_id, /* track_host */ false); // woke up from sleep, the cache is still held
        return;
    }
    // use the real usage, not the estimate
    auto & info = it->second.memory;
    info.effective = memory;
    release(name, replica_id); // release clears the in-flight host charge
    reserve(name, replica_id, /* track_host */ false);
    calibrate(*memory, server_replica_key(name, replica_id));
    if (info.status == SERVER_MODEL_MEMORY_FAILED && info.n_attempts < 2) {
        // the model was maybe not downloaded at measure time, retry
        info.status = SERVER_MODEL_MEMORY_UNMEASURED;
        enqueue_measure(name);
    }
}

void server_models_sched::on_sleeping(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id) {
    check_lock(lk);
    release(name, replica_id);
}

void server_models_sched::on_unloaded(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id) {
    check_lock(lk);
    release(name, replica_id);
}

void server_models_sched::cancel_measurements(std::unique_lock<std::mutex> & lk) {
    check_lock(lk);
    measure_queue.clear();
    if (measure_proc) {
        SRV_INF("stopping measure process for model name=%s\n", measuring.c_str());
        measure_proc->terminate();
        // the monitor reaps it and clears measuring
    }
}

bool server_models_sched::is_measuring(std::unique_lock<std::mutex> & lk) {
    check_lock(lk);
    return !measuring.empty();
}

void server_models_sched::enqueue_measure(const std::string & name, bool front) {
    auto it = models.mapping.find(name);
    if (it == models.mapping.end() || it->second.memory.status != SERVER_MODEL_MEMORY_UNMEASURED) {
        return;
    }
    auto pos = std::find(measure_queue.begin(), measure_queue.end(), name);
    if (pos != measure_queue.end()) {
        if (!front) {
            return; // already queued
        }
        measure_queue.erase(pos);
    }
    if (front) {
        measure_queue.push_front(name);
    } else {
        measure_queue.push_back(name);
    }
    measure_next();
}

void server_models_sched::measure_next() {
    if (!measuring.empty()) {
        return; // one measure child at a time
    }
    while (!measure_queue.empty()) {
        std::string name = std::move(measure_queue.front());
        measure_queue.pop_front();
        auto it = models.mapping.find(name);
        if (it == models.mapping.end() || it->second.memory.status != SERVER_MODEL_MEMORY_UNMEASURED) {
            continue; // removed or measured meanwhile
        }
        auto & inst = it->second;

        // same effective args as the replica 0 inference child, no device override, --offline: never download
        std::vector<std::string> child_args;
        inst.meta.update_args(models.ctx_preset, models.bin_path, 0, child_args, std::string());
        child_args.push_back("--offline");
        std::vector<std::string> child_env = models.base_env;
        child_env.push_back(std::string(SERVER_ENV_ROUTER_PORT) + "=" + std::to_string(models.base_params.port));
        child_env.push_back(std::string(SERVER_ENV_CHILD_ROLE) + "=" + server_role_type_to_str(SERVER_ROLE_MEASURE));

        auto proc = std::make_shared<server_subproc>();
        if (!proc->sproc.create(child_args, subprocess_option_no_window, child_env)) {
            SRV_ERR("failed to spawn measure process for model name=%s\n", name.c_str());
            inst.memory.status = SERVER_MODEL_MEMORY_FAILED;
            continue;
        }
        {
            // logging only: prove what device config the measure child receives
            const auto arg_value = [&](const char * opt) -> std::string {
                for (size_t i = 0; i + 1 < child_args.size(); i++) {
                    if (child_args[i] == opt) {
                        return child_args[i + 1];
                    }
                }
                return "-";
            };
            SRV_INF("spawn_config model=%s replica=measure role=measure args_device=%s split_mode=%s main_gpu=%s tensor_split=%s\n",
                name.c_str(), arg_value("--device").c_str(), arg_value("--split-mode").c_str(),
                arg_value("--main-gpu").c_str(), arg_value("--tensor-split").c_str());
        }
        SRV_INF("measuring memory for model name=%s\n", name.c_str());
        inst.memory.status = SERVER_MODEL_MEMORY_MEASURING;
        inst.memory.n_attempts++;
        measuring    = name;
        measure_proc = proc;
        models.watch_child(name, proc, SERVER_ROLE_MEASURE, 0, MEASURE_TIMEOUT);
        return;
    }
}

void server_models_sched::on_measure_exit(const std::string & name, const std::shared_ptr<server_subproc> & proc, int exit_code) {
    std::lock_guard<std::mutex> lk(models.mutex);
    if (measure_proc != proc) {
        return; // not the child we are waiting for
    }
    measure_proc.reset();
    measuring.clear();
    auto it = models.mapping.find(name);
    if (it != models.mapping.end() && it->second.memory.status == SERVER_MODEL_MEMORY_MEASURING) {
        // exited without a result: crashed, or killed after the timeout
        SRV_WRN("measure process for model name=%s exited with status %d before reporting, memory limits will not apply to it\n",
            name.c_str(), exit_code);
        it->second.memory.status = SERVER_MODEL_MEMORY_FAILED;
        models.notify_sse("model_memory", name, it->second.memory.to_json());
    }
    models.cv.notify_all();
    measure_next();
}

void server_models_sched::handle_measured(const std::string & name, const json & payload) {
    std::lock_guard<std::mutex> lk(models.mutex);
    auto it = models.mapping.find(name);
    if (it == models.mapping.end()) {
        return;
    }
    auto & info = it->second.memory;
    const std::string result = json_value(payload, "result", std::string());

    bool ok = result == "measured";
    if (ok) {
        try {
            info.min = server_model_memory::from_json(payload.at("min"));
            info.max = server_model_memory::from_json(payload.at("max"));
        } catch (const std::exception & e) {
            SRV_ERR("malformed memory measurement for model name=%s: %s\n", name.c_str(), e.what());
            info.min.reset();
            info.max.reset();
            ok = false;
        }
    } else {
        SRV_WRN("measuring memory for model name=%s failed: %s\n",
            name.c_str(), json_value(payload, "error", std::string("unknown error")).c_str());
    }

    if (ok) {
        info.status = SERVER_MODEL_MEMORY_MEASURED;
        calibrate(*info.max, ""); // latest view of the devices
        const auto & mn = *info.min;
        const auto & mx = *info.max;
        for (size_t i = 0; i < mn.devices.size() && i < mx.devices.size(); i++) {
            if (!mn.devices[i].is_device() || mn.devices[i].name != mx.devices[i].name) {
                continue;
            }
            SRV_INF("model name=%s needs on %s: %zu MiB at n_ctx=%u (min), %zu MiB at n_ctx=%u (max), %zu MiB free\n",
                name.c_str(), mn.devices[i].name.c_str(),
                mn.devices[i].self() / (1024 * 1024), mn.n_ctx,
                mx.devices[i].self() / (1024 * 1024), mx.n_ctx,
                mx.devices[i].free   / (1024 * 1024));
        }
    } else {
        info.status = SERVER_MODEL_MEMORY_FAILED;
    }
    models.notify_sse("model_memory", name, info.to_json());
    models.cv.notify_all();
}

void server_models_sched::calibrate(const server_model_memory & mem, const std::string & reporter) {
    for (const auto & d : mem.devices) {
        if (!d.is_device() || d.total == 0) {
            continue;
        }
        // other instances are tracked, so they are not external (CUDA counts them in free, Metal does not)
        int64_t tracked = 0;
        for (const auto & [name, devs] : held) {
            if (name == reporter) {
                continue;
            }
            auto h = devs.find(d.name);
            if (h != devs.end()) {
                tracked += (int64_t) h->second;
            }
        }
        // a measure child allocates nothing, its free does not include self
        const int64_t self = reporter.empty() ? 0 : (int64_t) d.self();
        auto & dm = device_memory[d.name];
        dm.total    = (int64_t) d.total;
        dm.external = std::max<int64_t>(0, dm.total - (int64_t) d.free - self - tracked);
        SRV_DBG("device %s: total=%" PRId64 " MiB, external=%" PRId64 " MiB, available=%" PRId64 " MiB\n",
            d.name.c_str(), dm.total / (1024 * 1024), dm.external / (1024 * 1024), available(d.name) / (1024 * 1024));
    }
}

void server_models_sched::reserve(const std::string & name, int replica_id, bool track_host) {
    auto it = models.mapping.find(name);
    const std::string key = server_replica_key(name, replica_id);
    if (it == models.mapping.end()) {
        return;
    }
    if (track_host) {
        // the in-flight host charge: MemAvailable does not see it until the child allocates;
        // refresh it even when the device charge already exists, the live slot count moved.
        // The divisor counts the replicas sharing the budget: the subject itself when it is
        // already running, otherwise the +1 inside host_charge_of counts it
        size_t live_slots = count_running();
        if (replica_id >= 0 && replica_id < (int) it->second.replicas.size()
                && it->second.replicas[replica_id].is_running()) {
            live_slots--;
        }
        const int64_t hcharge = host_charge_of(it->second.memory.min, it->second.meta.args,
                models.base_params.cache_ram_mib, live_slots);
        if (hcharge > 0) {
            host_inflight[key] = (size_t) hcharge;
        } else {
            host_inflight.erase(key);
        }
    }
    if (held.count(key)) {
        return;
    }
    const auto & info = it->second.memory;
    // prefer real usage over the estimate
    const auto & mem = info.effective ? info.effective : info.min;
    std::string device;
    if (replica_id >= 0 && replica_id < (int) it->second.replicas.size()) {
        device = it->second.replicas[replica_id].device;
    }
    if (!device.empty()) {
        // a pinned replica occupies its designated device only: the measured rows live on
        // the replica 0 device, the footprint is projected onto the target
        if (!mem) {
            SRV_WRN("model name=%s replica %d has no memory measurement, admission on device %s is unchecked\n",
                    name.c_str(), replica_id, device.c_str());
            return;
        }
        size_t total = 0;
        for (const auto & d : mem->devices) {
            if (d.is_device() && d.total > 0) {
                total += d.self();
            }
        }
        // a multi-member list holds one shard per member: charge the member its own row,
        // the summed footprint for a member without one, as server_memory_deficit checks it
        const auto members = string_split<std::string>(device, ',');
        for (const auto & dev : members) {
            size_t charge = total;
            if (members.size() > 1) {
                for (const auto & d : mem->devices) {
                    if (d.is_device() && d.total > 0 && d.name == dev) {
                        charge = d.self();
                        break;
                    }
                }
            }
            held[key][dev] = charge;
        }
        return;
    }
    if (!mem) {
        return;
    }
    auto & devs = held[key];
    for (const auto & d : mem->devices) {
        if (d.is_device() && d.total > 0) {
            devs[d.name] = d.self();
        }
    }
}

void server_models_sched::release(const std::string & name, int replica_id) {
    const std::string key = server_replica_key(name, replica_id);
    held.erase(key);
    host_inflight.erase(key);
}

void server_models_sched::charge_admission(const std::string & name, int replica_id) {
    reserve(name, replica_id);
}

void server_models_sched::release_admission(const std::string & name, int replica_id) {
    release(name, replica_id);
}

bool server_models_sched::admission_charged(const std::string & name, int replica_id) {
    return held.count(server_replica_key(name, replica_id)) > 0;
}

// the growth-delta entry point of the dynamic cache resize: the physical delta between the
// growth ack and the child's next memory report is not in host_inflight yet, the router
// adjusts it here so available("Host") sees it during the gap
bool server_models_sched::reserve_host_delta(const std::string & key, int64_t bytes) {
    if (bytes <= 0) {
        return false;
    }
    auto it = host_inflight.find(key);
    const int64_t base = it == host_inflight.end() ? 0 : (int64_t) it->second;
    host_inflight[key] = (size_t) (base + bytes);
    return true;
}

void server_models_sched::release_host_delta(const std::string & key, int64_t bytes) {
    auto it = host_inflight.find(key);
    if (it == host_inflight.end()) {
        return;
    }
    const int64_t rest = (int64_t) it->second - bytes;
    if (rest <= 0) {
        host_inflight.erase(it); // same baseline handling as reserve(): a non-positive charge is erased
    } else {
        it->second = (size_t) rest;
    }
}

void server_models_sched::with_admission_lock(const std::function<void (std::unique_lock<std::mutex> &)> & fn) {
    std::unique_lock<std::mutex> lk(models.mutex);
    fn(lk);
}

int64_t server_models_sched::available(const std::string & dev, const std::string & exclude_key) const {
    if (dev == "Host") {
        // real free DRAM: running children are already outside MemAvailable, so only the
        // in-flight charges of admissions whose child has not allocated yet are subtracted
        const int64_t free = host_free_bytes();
        if (free < 0) {
            return INT64_MAX;
        }
        int64_t n_inflight = 0;
        for (const auto & [key, bytes] : host_inflight) {
            if (key == exclude_key) {
                continue; // the subject replica's own charge does not block its own admission
            }
            n_inflight += (int64_t) bytes;
        }
        return free - n_inflight;
    }
    auto dm = device_memory.find(dev);
    if (dm == device_memory.end()) {
        return INT64_MAX; // never reported, nothing to check against
    }
    int64_t n_held = 0;
    for (const auto & [name, devs] : held) {
        if (name == exclude_key) {
            continue; // the subject replica's own charge does not block its own admission
        }
        auto h = devs.find(dev);
        if (h != devs.end()) {
            n_held += (int64_t) h->second;
        }
    }
    return dm->second.total - dm->second.external - n_held;
}

// a pinned device without a measured row is still checkable: the router probes the driver
// directly, the memory of a running replica is already excluded from the reported free
int64_t server_models_sched::probe_available(const std::string & dev) const {
    auto * gdev = ggml_backend_dev_by_name(dev.c_str());
    if (gdev == nullptr) {
        return -1;
    }
    size_t free = 0, total = 0;
    ggml_backend_dev_memory(gdev, &free, &total);
    if (total == 0) {
        return -1;
    }
    if (!probe_logged) {
        probe_logged = true;
        SRV_INF("%s", "probing the device memory from the router for a pinned device that never reported\n");
    }
    return (int64_t) free;
}

bool server_models_sched::device_accommodates(const std::string & name, const std::string & device) const {
    auto it = models.mapping.find(name);
    if (it == models.mapping.end() || !memory_enabled() || !it->second.memory.min) {
        return true; // unmeasured or VRAM accounting off: nothing to check against, same as deficit()
    }
    size_t estimate = 0;
    for (const auto & d : it->second.memory.min->devices) {
        if (d.is_device() && d.total > 0) {
            estimate += d.self();
        }
    }
    const int64_t margin = (int64_t) models.base_params.models_memory_margin * 1024 * 1024;
    int64_t avail_total = available(device);
    if (device_memory.count(device) == 0) {
        avail_total = probe_available(device);
        if (avail_total < 0) {
            return false; // unmeasurable: not a no-eviction candidate
        }
    }
    return (int64_t) estimate <= avail_total - margin;
}

bool server_models_sched::device_measurable(const std::string & device) const {
    return device_memory.count(device) != 0 || probe_available(device) >= 0;
}

bool server_models_sched::probe_blocked(const std::string & name, int replica_id) const {
    auto it = models.mapping.find(name);
    if (it == models.mapping.end() || replica_id < 0 || replica_id >= (int) it->second.replicas.size()) {
        return false;
    }
    const std::string & device = it->second.replicas[replica_id].device;
    if (device.empty()) {
        return false;
    }
    // the device may be a list: the joined string is not a backend device name,
    // check every member on its own instead
    for (const auto & dev : string_split<std::string>(device, ',')) {
        if (device_memory.count(dev) || probe_available(dev) >= 0) {
            continue;
        }
        return true;
    }
    return false;
}

std::map<std::string, size_t> server_models_sched::deficit(const std::string & name, int replica_id) const {
    auto it = models.mapping.find(name);
    if (it == models.mapping.end() || !it->second.memory.min) {
        return {};
    }
    std::vector<std::pair<std::string, size_t>> rows;
    for (const auto & d : it->second.memory.min->devices) {
        if (d.kind == "host") {
            continue; // the host footprint is charged below, not per device
        }
        if (!memory_enabled() || !d.is_device() || d.total == 0) {
            continue; // VRAM accounting is gated by --models-memory-margin, buffer types are unmeasured
        }
        rows.emplace_back(d.name, d.self());
    }
    const int64_t host_charge = host_charge_of(it->second.memory.min, it->second.meta.args,
            models.base_params.cache_ram_mib, count_running());
    std::string device;
    if (replica_id >= 0 && replica_id < (int) it->second.replicas.size()) {
        device = it->second.replicas[replica_id].device;
    }
    if (!device.empty()) {
        // a pinned replica loads entirely on its designated device; the measure report
        // renders the model's real config, so project the summed footprint onto it
        bool measured_here = false;
        for (const auto & [dev, self] : rows) {
            if (dev == device) {
                measured_here = true;
                break;
            }
        }
        // a list device is measured per member, there is no projection to warn about
        if (!measured_here && device.find(',') == std::string::npos
                && projected_warned.insert(name + "#" + device).second) {
            SRV_WRN("model name=%s: the footprint on device %s is projected from the replica 0 measurement, not measured there\n",
                    name.c_str(), device.c_str());
        }
    }
    const int64_t margin = (int64_t) models.base_params.models_memory_margin * 1024 * 1024;
    // the subject replica's own claim-time charge must not count against its admission
    const std::string self_key = server_replica_key(name, replica_id);
    auto missing = server_memory_deficit(rows, device,
            [this, &self_key](const std::string & dev) { return available(dev, self_key); },
            [this](const std::string & dev) {
                const int64_t p = probe_available(dev);
                return p < 0 ? INT64_MAX : p;
            },
            margin);
    // the host footprint is checked on its own: a designated device must not absorb host bytes
    const int64_t host_avail = available("Host", self_key);
    if (host_charge > 0 && host_avail != INT64_MAX && host_charge > host_avail - margin) {
        missing["Host"] = (size_t) (host_charge - std::max<int64_t>(0, host_avail - margin));
    }
    // an empty footprint on a device under the margin yields a zero deficit: it is not a short
    // fall, keeping it would refuse the admission and print a zero quantity
    for (auto mit = missing.begin(); mit != missing.end(); ) {
        if (mit->second == 0) {
            mit = missing.erase(mit);
        } else {
            ++mit;
        }
    }
    return missing;
}

bool server_models_sched::eviction_can_resolve(const std::map<std::string, size_t> & missing, const std::string & exclude_key) const {
    if (missing.empty()) {
        return true; // a capacity rejection, eviction frees slots
    }
    if (missing.count("Host") > 0) {
        return true; // evicting any replica frees its prompt cache
    }
    for (const auto & [key, devs] : held) {
        if (key == exclude_key) {
            continue; // the subject replica's own charge cannot be freed by evicting others
        }
        for (const auto & [dev, bytes] : devs) {
            if (missing.count(dev)) {
                return true;
            }
        }
    }
    return false;
}

bool server_models_sched::pool_destination_available(std::unique_lock<std::mutex> & lk, const std::string & name, int replica_id) {
    check_lock(lk);
    if (replica_id == 0) {
        return false; // the original replica is admitted against its own device, not the pool
    }
    auto it = models.mapping.find(name);
    if (it == models.mapping.end() || it->second.meta.dupe_devices.empty()) {
        return false;
    }
    std::vector<std::string> occupied;
    for (const auto & [other_name, other] : models.mapping) {
        for (const auto & r : other.replicas) {
            if (r.is_running() && !r.device.empty()) {
                for (const auto & dev : string_split<std::string>(r.device, ',')) {
                    occupied.push_back(dev);
                }
            }
        }
    }
    for (const auto & [dev, key] : models.device_reservations) {
        occupied.push_back(dev);
    }
    for (const auto & dev : it->second.meta.dupe_devices) {
        if (std::find(occupied.begin(), occupied.end(), dev) == occupied.end()
                && device_accommodates(name, dev)) {
            return true;
        }
    }
    return false;
}
