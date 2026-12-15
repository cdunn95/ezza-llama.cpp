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
// it never picks a tier or forces anything
struct server_session_store_record : server_session_store {
    void persist(const std::string & model, int replica_id,
                 const std::string & owner_hash, const json & state) override {
        GGML_UNUSED(replica_id);
        if (owner_hash.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lk(mutex);
        if (records.size() >= limit) {
            records.erase(records.begin());
        }
        records[model + "#" + owner_hash] = state;
    }

    bool restore(const std::string & model, int replica_id,
                 const std::string & owner_hash, json & state) override {
        GGML_UNUSED(replica_id);
        std::lock_guard<std::mutex> lk(mutex);
        auto it = records.find(model + "#" + owner_hash);
        if (it == records.end()) {
            return false;
        }
        state = it->second;
        return true;
    }

    std::mutex mutex;
    std::map<std::string, json> records; // "model#owner_hash" -> latest persist metadata
    size_t limit = 256;
};
