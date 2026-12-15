#pragma once

#include "server-common.h"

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
