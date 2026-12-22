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
// Fail-fast: try_acquire never blocks the inference thread, it returns an
// invalid claim when the cumulative budget is exhausted and the caller drops
// the job.
//
// Fallback: when the table is unavailable or corrupt the budget is inert and
// per-process behavior stands (try_acquire succeeds, release is a no-op).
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

    // non-blocking: succeeds when the sum of live claims + mib <= total_mib.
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

    uint64_t n_acquired_ = 0;
    uint64_t n_denied_   = 0;
};
