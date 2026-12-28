#include "server-kv-budget.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "server-common.h"

#if defined(__linux__)
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <signal.h>
#endif

namespace {

constexpr uint32_t KV_BUDGET_MAGIC     = 0x4456424b; // 'KBVD' in little endian
constexpr uint32_t KV_BUDGET_EXT_MAGIC = 0x4556424b; // 'KBVE' in little endian
constexpr uint32_t KV_BUDGET_VERSION   = 1;
constexpr int      KV_BUDGET_MAX_CLAIMS = 64;

// shared table, fixed capacity so generations with different configs share a layout
struct kv_budget_table_header {
    uint32_t magic;
    uint32_t version;
    uint32_t reserved;
    uint32_t pad;
    uint64_t total_mib; // the effective cap, kept in sync with the ext block by the router
};

struct kv_budget_claim_rec {
    uint64_t seq;       // 0 = free
    uint32_t pid;
    uint32_t pad0;
    uint64_t starttime; // pid-reuse check, mirrors the permit pool
    uint64_t mib;
};

static_assert(sizeof(kv_budget_table_header) == 24, "header size");
static_assert(sizeof(kv_budget_claim_rec) == 32, "claim record size");

// appended after the claim records, an old binary never sees it: its table size
// stops at the claim records and a claim record layout is untouched by the router
struct kv_budget_table_ext {
    uint32_t magic;          // KV_BUDGET_EXT_MAGIC, 0 = a table written before the ext block
    uint32_t version;
    uint64_t router_cap_mib; // the cap the router wrote, children never change it
    uint64_t generation;     // bumped on every router cap change
    uint32_t owner_pid;      // the router that wrote the ext, 0 = unknown
    uint32_t pad0;
    uint64_t owner_start;    // pid-reuse check for the owner, mirrors the claim records
};

static_assert(sizeof(kv_budget_table_ext) == 40, "ext size");

constexpr size_t KV_BUDGET_TABLE_SIZE = sizeof(kv_budget_table_header)
        + (size_t) KV_BUDGET_MAX_CLAIMS * sizeof(kv_budget_claim_rec)
        + sizeof(kv_budget_table_ext);

kv_budget_table_ext * kv_budget_ext_ptr(void * map) {
    return (kv_budget_table_ext *) ((char *) map + sizeof(kv_budget_table_header)
                                    + (size_t) KV_BUDGET_MAX_CLAIMS * sizeof(kv_budget_claim_rec));
}

// field 22 (starttime) of /proc/<pid>/stat, same helper as the permit pool
uint64_t proc_starttime(pid_t pid) {
#if defined(__linux__)
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int) pid);
    FILE * f = fopen(path, "r");
    if (!f) {
        return 0;
    }
    char buf[2048];
    uint64_t now = 0;
    if (fgets(buf, sizeof(buf), f)) {
        char * p = strrchr(buf, ')');
        if (p) {
            p++;
            for (int i = 0; i < 19 && *p; i++) {
                while (*p == ' ') {
                    p++;
                }
                p = strchr(p, ' ');
            }
            if (p) {
                now = strtoull(p + 1, nullptr, 10);
            }
        }
    }
    fclose(f);
    return now;
#else
    (void) pid;
    return 0;
#endif
}

bool pid_alive_with_starttime(pid_t pid, uint64_t starttime) {
#if defined(__linux__)
    if (pid <= 0 || kill(pid, 0) != 0) {
        return false;
    }
    return proc_starttime(pid) == starttime;
#else
    (void) pid; (void) starttime;
    return true;
#endif
}

} // namespace

struct server_kv_budget::impl {
#if defined(__linux__)
    int  table_fd   = -1;
    int  lock_fd    = -1;
    void * table_map = nullptr;
    size_t table_size = 0;
    kv_budget_table_header * header = nullptr;
    kv_budget_claim_rec * recs = nullptr;
    kv_budget_table_ext * ext = nullptr;

    pid_t  self_pid   = 0;
    uint64_t self_start = 0;

    bool ok = false;
    bool blocked = false;      // the mechanism is inaccessible, fail closed
    bool flock_warned = false; // logged once, claims keep retrying

    // serializes the threads of this process around the table. flock binds to the open file
    // description, so two threads sharing lock_fd both "hold" it and the first one to unlock
    // exposes the other one in the middle of its update
    std::mutex mtx;

    std::atomic<uint64_t> next_seq{0};

    uint64_t effective_cap() const {
        if (ext && ext->magic == KV_BUDGET_EXT_MAGIC && ext->router_cap_mib > 0) {
            return ext->router_cap_mib;
        }
        return header->total_mib;
    }

    int open_file(const std::string & path) {
        return open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    }
#endif
};

server_kv_budget::server_kv_budget(const std::string & dir, size_t total_mib)
    : d(new impl) {
#if defined(__linux__)
    if (total_mib == 0) {
        return; // disabled by config, claims stay inert
    }
    std::string coord = dir + "/.kv-budget";
    if (mkdir(coord.c_str(), 0755) != 0 && errno != EEXIST) {
        SRV_ERR("kv budget: cannot create %s: %s, staging claims fail closed\n", coord.c_str(), strerror(errno));
        d->blocked = true;
        return;
    }
    d->lock_fd = d->open_file(dir + "/.kv-budget/lock");
    if (d->lock_fd < 0) {
        SRV_ERR("kv budget: cannot open lock: %s, staging claims fail closed\n", strerror(errno));
        d->blocked = true;
        return;
    }
    d->table_fd = d->open_file(coord + "/table");
    if (d->table_fd < 0) {
        SRV_ERR("kv budget: cannot open table: %s, staging claims fail closed\n", strerror(errno));
        d->blocked = true;
        return;
    }
    // serialize init across replicas: hold the lock through sizing, mapping and
    // first generation; error returns leave the lock to the destructor's close
    if (flock(d->lock_fd, LOCK_EX) != 0) {
        SRV_ERR("kv budget: cannot lock table: %s, staging claims fail closed\n", strerror(errno));
        d->blocked = true;
        return;
    }
    d->table_size = KV_BUDGET_TABLE_SIZE;
    if (ftruncate(d->table_fd, (off_t) d->table_size) != 0) {
        SRV_ERR("kv budget: cannot size table: %s, staging claims fail closed\n", strerror(errno));
        d->blocked = true;
        return;
    }
    d->table_map = mmap(nullptr, d->table_size, PROT_READ | PROT_WRITE, MAP_SHARED, d->table_fd, 0);
    if (d->table_map == MAP_FAILED) {
        d->table_map = nullptr;
        SRV_ERR("kv budget: cannot mmap table: %s, staging claims fail closed\n", strerror(errno));
        d->blocked = true;
        return;
    }
    d->header = (kv_budget_table_header *) d->table_map;
    d->recs   = (kv_budget_claim_rec *) ((char *) d->table_map + sizeof(kv_budget_table_header));
    d->ext    = kv_budget_ext_ptr(d->table_map);

    if (d->header->magic != KV_BUDGET_MAGIC) {
        d->header->magic     = KV_BUDGET_MAGIC;
        d->header->version   = KV_BUDGET_VERSION;
        d->header->total_mib = (uint64_t) total_mib;
        for (int i = 0; i < KV_BUDGET_MAX_CLAIMS; i++) {
            d->recs[i] = kv_budget_claim_rec{0, 0, 0, 0, 0};
        }
        // the ext block stays zeroed: the cap is router-owned, the first
        // router write migrates the table
        memset(d->ext, 0, sizeof(*d->ext));
    }
    flock(d->lock_fd, LOCK_UN);
    d->self_pid   = getpid();
    d->self_start = proc_starttime(d->self_pid);
    d->ok = true;
#endif
}

server_kv_budget::~server_kv_budget() {
#if defined(__linux__)
    // release this process's claims on a clean exit, the janitor covers crashes
    if (d->ok && d->lock_fd >= 0 && flock(d->lock_fd, LOCK_EX) == 0) {
        for (int i = 0; i < KV_BUDGET_MAX_CLAIMS; i++) {
            if (d->recs[i].seq != 0 && d->recs[i].pid == (uint32_t) d->self_pid &&
                    d->recs[i].starttime == d->self_start) {
                d->recs[i].seq = 0;
                d->recs[i].mib = 0;
            }
        }
        flock(d->lock_fd, LOCK_UN);
    }
    if (d->table_map && d->table_map != MAP_FAILED) {
        munmap(d->table_map, d->table_size);
    }
    if (d->table_fd >= 0) {
        close(d->table_fd);
    }
    if (d->lock_fd >= 0) {
        close(d->lock_fd);
    }
#endif
    delete d;
}

void server_kv_budget::cleanup_locked() {
#if defined(__linux__)
    if (!d->ok || d->lock_fd < 0) {
        return;
    }
    if (flock(d->lock_fd, LOCK_EX) != 0) {
        return;
    }
    for (int i = 0; i < KV_BUDGET_MAX_CLAIMS; i++) {
        kv_budget_claim_rec & r = d->recs[i];
        if (r.seq == 0) {
            continue;
        }
        if (!pid_alive_with_starttime((pid_t) r.pid, r.starttime)) {
            r.seq = 0; // the dead child never released its claim
            r.mib = 0;
        }
    }
    flock(d->lock_fd, LOCK_UN);
#else
#endif
}

void server_kv_budget::cleanup() {
#if defined(__linux__)
    std::lock_guard<std::mutex> lk(d->mtx);
    cleanup_locked();
#endif
}

bool server_kv_budget::enabled() const {
#if defined(__linux__)
    return d->ok;
#else
    return false;
#endif
}

server_kv_budget::claim server_kv_budget::try_acquire(size_t mib) {
#if defined(__linux__)
    if (!d->ok) {
        if (d->blocked) {
            // fail closed: the mechanism is inaccessible, the caller drops the job
            n_denied_++;
            return claim{0};
        }
        // disabled: per-process behavior stands, the claim is a local token
        n_acquired_++;
        return claim{d->next_seq.fetch_add(1, std::memory_order_relaxed) + 1};
    }
    if (mib == 0) {
        return claim{0};
    }

    // one critical section for the sweep, the lock and the table update: the flock alone does
    // not exclude the sibling threads of this process
    std::lock_guard<std::mutex> lk(d->mtx);

    cleanup_locked();
    if (flock(d->lock_fd, LOCK_EX) != 0) {
        // fail closed for this claim, the next one retries the lock
        if (!d->flock_warned) {
            d->flock_warned = true;
            SRV_WRN("kv budget: flock failed, new staging claims fail closed: %s\n", strerror(errno));
        }
        n_denied_++;
        return claim{0};
    }
    size_t used = 0;
    for (int i = 0; i < KV_BUDGET_MAX_CLAIMS; i++) {
        if (d->recs[i].seq != 0) {
            used += (size_t) d->recs[i].mib;
        }
    }
    // the cap is re-read under the flock: the router may have changed it since the last claim
    const size_t cap = (size_t) d->effective_cap();
    if (used + mib > cap) {
        flock(d->lock_fd, LOCK_UN);
        n_denied_++;
        return claim{0};
    }
    for (int i = 0; i < KV_BUDGET_MAX_CLAIMS; i++) {
        if (d->recs[i].seq == 0) {
            d->recs[i].seq       = d->next_seq.fetch_add(1, std::memory_order_relaxed) + 1;
            d->recs[i].pid       = (uint32_t) d->self_pid;
            d->recs[i].starttime = d->self_start;
            d->recs[i].mib       = (uint64_t) mib;
            flock(d->lock_fd, LOCK_UN);
            n_acquired_++;
            return claim{d->recs[i].seq};
        }
    }
    flock(d->lock_fd, LOCK_UN);
    n_denied_++;
    return claim{0};
#else
    n_acquired_++;
    return claim{1};
#endif
}

void server_kv_budget::release(server_kv_budget::claim c) {
    if (c.seq == 0) {
        return;
    }
#if defined(__linux__)
    if (!d->ok || d->lock_fd < 0) {
        return;
    }

    std::lock_guard<std::mutex> lk(d->mtx);

    if (flock(d->lock_fd, LOCK_EX) != 0) {
        return;
    }
    for (int i = 0; i < KV_BUDGET_MAX_CLAIMS; i++) {
        kv_budget_claim_rec & r = d->recs[i];
        if (r.seq == c.seq && r.pid == (uint32_t) d->self_pid && r.starttime == d->self_start) {
            r.seq = 0;
            r.mib = 0;
            break;
        }
    }
    flock(d->lock_fd, LOCK_UN);
#endif
}

size_t server_kv_budget::total_mib() const {
#if defined(__linux__)
    if (!d->ok) {
        return 0;
    }
    return (size_t) d->effective_cap(); // approximate, no lock
#else
    return 0;
#endif
}

size_t server_kv_budget::used_mib() const {
#if defined(__linux__)
    if (!d->ok) {
        return 0;
    }
    size_t used = 0;
    for (int i = 0; i < KV_BUDGET_MAX_CLAIMS; i++) {
        if (d->recs[i].seq != 0) {
            used += (size_t) d->recs[i].mib;
        }
    }
    return used;
#else
    return 0;
#endif
}

bool server_kv_budget_write_cap(const std::string & dir, size_t total_mib, std::string & err) {
#if defined(__linux__)
    if (total_mib == 0) {
        err = "the staging cap must be positive";
        return false;
    }
    std::string coord = dir + "/.kv-budget";
    if (mkdir(coord.c_str(), 0755) != 0 && errno != EEXIST) {
        err = string_format("cannot create %s: %s", coord.c_str(), strerror(errno));
        return false;
    }
    const int lock_fd  = open((coord + "/lock").c_str(),  O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock_fd < 0) {
        err = string_format("cannot open the budget lock: %s", strerror(errno));
        return false;
    }
    const int table_fd = open((coord + "/table").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (table_fd < 0) {
        err = string_format("cannot open the budget table: %s", strerror(errno));
        close(lock_fd);
        return false;
    }

    bool result = false;
    if (flock(lock_fd, LOCK_EX) != 0) {
        err = string_format("cannot lock the budget table: %s", strerror(errno));
    } else {
        void * map = MAP_FAILED;
        if (ftruncate(table_fd, (off_t) KV_BUDGET_TABLE_SIZE) != 0) {
            err = string_format("cannot size the budget table: %s", strerror(errno));
        } else {
            map = mmap(nullptr, KV_BUDGET_TABLE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, table_fd, 0);
            if (map == MAP_FAILED) {
                err = string_format("cannot mmap the budget table: %s", strerror(errno));
            } else {
                auto * header = (kv_budget_table_header *) map;
                auto * recs   = (kv_budget_claim_rec *) ((char *) map + sizeof(kv_budget_table_header));
                auto * ext    = kv_budget_ext_ptr(map);

                const pid_t self        = getpid();
                const uint64_t self_start = proc_starttime(self);

                bool fresh = false;
                if (header->magic != KV_BUDGET_MAGIC) {
                    header->magic     = KV_BUDGET_MAGIC;
                    header->version   = KV_BUDGET_VERSION;
                    header->total_mib = (uint64_t) total_mib;
                    for (int i = 0; i < KV_BUDGET_MAX_CLAIMS; i++) {
                        recs[i] = kv_budget_claim_rec{0, 0, 0, 0, 0};
                    }
                    memset(ext, 0, sizeof(*ext));
                    fresh = true;
                }

                if (ext->magic != KV_BUDGET_EXT_MAGIC) {
                    // migration: adopt the on-disk cap into the router-owned schema,
                    // the write below bumps generation from 0 to 1
                    ext->magic          = KV_BUDGET_EXT_MAGIC;
                    ext->version        = 1;
                    ext->router_cap_mib = header->total_mib;
                    ext->generation     = 0;
                    ext->owner_pid      = 0;
                    ext->owner_start    = 0;
                    if (!fresh) {
                        SRV_WRN("kv budget: the table had no router cap, adopting the on-disk cap %llu MiB\n",
                                (unsigned long long) header->total_mib);
                    }
                }

                const bool self_owner  = ext->owner_pid == (uint32_t) self && ext->owner_start == self_start;
                const bool owner_alive = !self_owner && pid_alive_with_starttime((pid_t) ext->owner_pid, ext->owner_start);
                if (owner_alive && ext->router_cap_mib != (uint64_t) total_mib) {
                    // a live router owns the table with another cap: refuse instead of
                    // a silent last-writer-wins overwrite
                    err = string_format(
                            "cache dir '%s' is already configured for %llu MiB by live router pid %u, refusing %zu MiB",
                            dir.c_str(), (unsigned long long) ext->router_cap_mib, ext->owner_pid, total_mib);
                } else {
                    if (fresh || ext->router_cap_mib != (uint64_t) total_mib) {
                        ext->router_cap_mib = (uint64_t) total_mib;
                        ext->generation++;
                        header->total_mib = (uint64_t) total_mib; // keep an old binary in sync
                        if (fresh) {
                            SRV_INF("kv budget: new table, cap %zu MiB, generation %llu\n",
                                    total_mib, (unsigned long long) ext->generation);
                        } else {
                            if (ext->owner_pid != 0) {
                                SRV_INF("kv budget: taking over the table from router pid %u, cap %zu MiB, generation %llu\n",
                                        ext->owner_pid, total_mib, (unsigned long long) ext->generation);
                            } else {
                                SRV_INF("kv budget: cap %zu MiB written, generation %llu\n",
                                        total_mib, (unsigned long long) ext->generation);
                            }
                        }
                    }
                    ext->owner_pid   = (uint32_t) self;
                    ext->owner_start = self_start;
                    result = true;
                }

                munmap(map, KV_BUDGET_TABLE_SIZE);
            }
        }
        flock(lock_fd, LOCK_UN);
    }
    close(table_fd);
    close(lock_fd);
    return result;
#else
    (void) dir; (void) total_mib; (void) err;
    return true; // no-op on Windows, the budget is inert there
#endif
}
