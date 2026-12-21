#pragma once

#include "server-common.h"

#include <map>
#include <mutex>

// persist + restore of a session's slot/checkpoint state around eviction/sleep/crash.
// default impl is a no-op; the cache team supplies the persistent one.
struct server_session_store {
    virtual ~server_session_store() = default;
    // called before a replica's context is released (evict, router sleep, child sleep)
    virtual void persist(const std::string & model, int replica_id,
                         const std::string & owner_hash, const json & state) { GGML_UNUSED(model); GGML_UNUSED(replica_id); GGML_UNUSED(owner_hash); GGML_UNUSED(state); }
    // called after a replica (re)starts and an owned session is re-placed onto it
    virtual bool restore(const std::string & model, int replica_id,
                         const std::string & owner_hash, json & state) { GGML_UNUSED(model); GGML_UNUSED(replica_id); GGML_UNUSED(owner_hash); GGML_UNUSED(state); return false; }
};

// records the persist metadata of the ownership handoffs; the reusable state itself stays
// in the child's prompt cache tiers (RAM/disk), so restore() only says a record exists,
// it never picks a tier or forces anything. The records are write-only from the child's
// perspective: they surface through the metrics and log lines only, never as cache data
struct server_session_store_record : server_session_store {
    struct record_t {
        int64_t ts_ms = 0;
        json    state;
    };

    void persist(const std::string & model, int replica_id,
                 const std::string & owner_hash, const json & state) override {
        GGML_UNUSED(replica_id);
        if (owner_hash.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lk(mutex);
        // evict the oldest record when over the cap
        while (records.size() >= limit) {
            auto oldest = records.begin();
            for (auto it = records.begin(); it != records.end(); ++it) {
                if (it->second.ts_ms < oldest->second.ts_ms) {
                    oldest = it;
                }
            }
            SRV_DBG("session record %s dropped at the %zu record cap\n", oldest->first.c_str(), limit);
            records.erase(oldest);
        }
        records[model + "#" + owner_hash] = record_t { ggml_time_ms(), state };
    }

    bool restore(const std::string & model, int replica_id,
                 const std::string & owner_hash, json & state) override {
        GGML_UNUSED(replica_id);
        std::lock_guard<std::mutex> lk(mutex);
        auto it = records.find(model + "#" + owner_hash);
        if (it == records.end()) {
            return false;
        }
        state = it->second.state;
        // consume: every sleep/evict/swap persists the state again before it goes away
        records.erase(it);
        return true;
    }

    std::mutex mutex;
    std::map<std::string, record_t> records; // "model#owner_hash" -> latest persist metadata
    size_t limit = 256;
};
