#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

// M7 global KV persistence permit coordination (rev E section 3-4).
//
// flock is the cross-process authority for mutual exclusion and ownership. A per-slot
// mutex and held ticket also exclude threads sharing one pool instance. The futex word
// is a notification hint only: every wake, including the 500 ms timeout, re-derives
// state from the ticket FIFO and flock(LOCK_NB). A shared-table marker names
// exactly one released ticket when its DONE update fails. Lock files are never unlinked while active,
// a new generation re-opens the same inode.
//
// A pool must not be inherited across fork without exec. Acquisition fails closed in
// an inherited child; construct a new pool there instead.
//
// POSIX only. On Windows the pool is a no-op and KV_THREADS is unenforced.
class server_kv_permit_pool {
public:
    // dir is the cache directory, the coordination files live under dir/.kv-permits/.
    // cpus empty: CPU-unbound cap of n_permits. cpus non-empty: permits bind 1:1 to
    // cpus[0..n_permits), strict pins the worker to the permit CPU at acquisition.
    server_kv_permit_pool(const std::string & dir, const std::vector<int> & cpus, bool strict, int n_permits);
    ~server_kv_permit_pool();

    server_kv_permit_pool(const server_kv_permit_pool &) = delete;
    server_kv_permit_pool & operator=(const server_kv_permit_pool &) = delete;

    // dormant wait until a permit is acquired, returns false when shutdown deferred it.
    // abort, when set, is checked at the 500 ms backstop so a parked worker cannot block
    // a sleep/exit join indefinitely
    bool acquire(int slot, const std::atomic<bool> * abort = nullptr);

    // non-blocking: true when the slot is free and we are the head ticket, false otherwise
    bool try_acquire(int slot, const std::atomic<bool> * abort = nullptr);

    void release(int slot);

    // wake every waiter, they abandon acquisition (deferred, not error)
    void shutdown();

    int n_slots() const { return n_slots_; }
    bool strict() const { return strict_; }
    int cpu(int slot) const { return slot < (int) cpus_.size() ? cpus_[slot] : -1; }

    uint64_t n_acquired() const { return n_acquired_.load(std::memory_order_relaxed); }
    uint64_t n_deferred() const { return n_deferred_.load(std::memory_order_relaxed); }

private:
    struct impl;
    impl * d;

    std::vector<int> cpus_;
    bool strict_;
    int n_slots_;
    std::atomic<uint64_t> n_acquired_{0};
    std::atomic<uint64_t> n_deferred_{0};
};