#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Global staging-RAM budget for the persistent-KV disk write queues.
//
// LLAMA_PERSISTENT_KV_RAM_MB is a CUMULATIVE cap on KV staging RAM across all
// replica children, not a per-process value: it bounds the total bytes held in
// DRAM by the write queues, released once each job has been written to disk.
// All children share one cap through a fixed-slot claim table on the cache
// SSD, flock is the sole authority, MiB granularity. Mirrors server_kv_permit_pool.
//
// An exhausted cap fails at once: try_acquire returns an invalid claim and the
// caller drops the job, it never waits for room. It does wait for the table
// though, the claim is taken under a blocking flock, so a slow filesystem or a
// replica holding the lock delays the call. Callers must not hold another lock
// across it.
//
// The cap is router-owned: the router writes it (with a generation number)
// through server_kv_budget_write_cap at registration/reload, children only
// read it, re-read under flock at claim time, so a cap change takes effect
// without a restart and never invalidates outstanding claims.
//
// Fail closed: when the table cannot be locked or mapped, new claims are
// denied (the caller drops the staging job, inference keeps running). A
// zero total_mib is a config choice, not a failure, it leaves the budget
// inert and claims succeed.
//
// POSIX only. On Windows the budget is a no-op.
class server_kv_budget {
public:
    // dir is the cache directory, the table lives under dir/.kv-budget/.
    // total_mib <= 0 leaves the budget inert (try_acquire still succeeds).
    explicit server_kv_budget(const std::string & dir, size_t total_mib);
    ~server_kv_budget();

    server_kv_budget(const server_kv_budget &) = delete;
    server_kv_budget & operator=(const server_kv_budget &) = delete;

    // opaque claim, seq == 0 is invalid (denied)
    struct claim {
        uint64_t seq = 0;
    };

    // succeeds when the sum of live claims + mib <= total_mib, it blocks on the
    // table lock described above.
    // Sweeps claims of dead processes first. Returns an invalid claim when
    // the budget is exhausted or mib == 0.
    claim try_acquire(size_t mib);

    // releases one claim, a no-op on an invalid claim
    void release(claim c);

    // drops the claims of dead processes, try_acquire does this internally
    void cleanup();

    bool enabled() const;

    size_t total_mib() const;
    size_t used_mib() const; // sum of live claims, approximate between flocks

    uint64_t n_acquired() const { return n_acquired_; }
    uint64_t n_denied() const { return n_denied_; }

private:
    struct impl;
    impl * d;

    // cleanup() with mtx held, try_acquire() runs it inside its own critical section
    void cleanup_locked();

    uint64_t n_acquired_ = 0;
    uint64_t n_denied_   = 0;
};

// router side: write the configured staging cap into the shared table and
// bump its generation, children never call this. Refuses (returns false,
// err set) when another live router owns the table with a different cap.
// A no-op returning true on non-POSIX.
bool server_kv_budget_write_cap(const std::string & dir, size_t total_mib, std::string & err);
