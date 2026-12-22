#include "server-kv-budget.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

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
constexpr uint32_t KV_BUDGET_VERSION   = 1;
constexpr int      KV_BUDGET_MAX_CLAIMS = 64;

// shared table, fixed capacity so generations with different configs share a layout
struct kv_budget_table_header {
    uint32_t magic;
    uint32_t version;
    uint32_t reserved;
    uint32_t pad;
    uint64_t total_mib; // the cap of the first generation, kept afterwards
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

    pid_t  self_pid   = 0;
    uint64_t self_start = 0;

    bool ok = false;
    size_t total_mib_eff = 0;

    std::atomic<uint64_t> next_seq{0};

    int open_file(const std::string & path) {
        return open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    }
#endif
};

server_kv_budget::server_kv_budget(const std::string & dir, size_t total_mib)
    : d(new impl) {
#if defined(__linux__)
    if (total_mib == 0) {
        return;
    }
    std::string coord = dir + "/.kv-budget";
    if (mkdir(coord.c_str(), 0755) != 0 && errno != EEXIST) {
        SRV_ERR("kv budget: cannot create %s: %s\n", coord.c_str(), strerror(errno));
        return;
    }
    d->lock_fd = d->open_file(dir + "/.kv-budget/lock");
    if (d->lock_fd < 0) {
        SRV_ERR("kv budget: cannot open lock: %s\n", strerror(errno));
        return;
    }
    d->table_fd = d->open_file(coord + "/table");
    if (d->table_fd < 0) {
        SRV_ERR("kv budget: cannot open table: %s\n", strerror(errno));
        return;
    }
    // serialize init across replicas: hold the lock through sizing, mapping and
    // first generation; error returns leave the lock to the destructor's close
    if (flock(d->lock_fd, LOCK_EX) != 0) {
        SRV_ERR("kv budget: cannot lock table: %s\n", strerror(errno));
        return;
    }
    d->table_size = sizeof(kv_budget_table_header) + (size_t) KV_BUDGET_MAX_CLAIMS * sizeof(kv_budget_claim_rec);
    if (ftruncate(d->table_fd, (off_t) d->table_size) != 0) {
        SRV_ERR("kv budget: cannot size table: %s\n", strerror(errno));
        return;
    }
    d->table_map = mmap(nullptr, d->table_size, PROT_READ | PROT_WRITE, MAP_SHARED, d->table_fd, 0);
    if (d->table_map == MAP_FAILED) {
        d->table_map = nullptr;
        SRV_ERR("kv budget: cannot mmap table: %s\n", strerror(errno));
        return;
    }
    d->header = (kv_budget_table_header *) d->table_map;
    d->recs   = (kv_budget_claim_rec *) ((char *) d->table_map + sizeof(kv_budget_table_header));

    if (d->header->magic != KV_BUDGET_MAGIC) {
        d->header->magic     = KV_BUDGET_MAGIC;
        d->header->version   = KV_BUDGET_VERSION;
        d->header->total_mib = (uint64_t) total_mib;
        for (int i = 0; i < KV_BUDGET_MAX_CLAIMS; i++) {
            d->recs[i] = kv_budget_claim_rec{0, 0, 0, 0, 0};
        }
    } else if (d->header->total_mib != (uint64_t) total_mib) {
        // the cap of the first generation wins, a later one only logs
        SRV_WRN("kv budget: table cap %llu MiB, configured %zu MiB, keeping the table\n",
                (unsigned long long) d->header->total_mib, total_mib);
    }
    flock(d->lock_fd, LOCK_UN);
    d->self_pid   = getpid();
    d->self_start = proc_starttime(d->self_pid);
    d->total_mib_eff = (size_t) d->header->total_mib;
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

void server_kv_budget::cleanup() {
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
        // inert: per-process behavior stands, the claim is a local token
        n_acquired_++;
        return claim{d->next_seq.fetch_add(1, std::memory_order_relaxed) + 1};
    }
    if (mib == 0) {
        return claim{0};
    }
    cleanup();
    if (flock(d->lock_fd, LOCK_EX) != 0) {
        // the lock is unavailable: fall back rather than brick the staging path
        SRV_WRN("kv budget: flock failed: %s\n", strerror(errno));
        d->ok = false;
        n_acquired_++;
        return claim{1};
    }
    size_t used = 0;
    for (int i = 0; i < KV_BUDGET_MAX_CLAIMS; i++) {
        if (d->recs[i].seq != 0) {
            used += (size_t) d->recs[i].mib;
        }
    }
    if (used + mib > d->total_mib_eff) {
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
    return d->ok ? d->total_mib_eff : 0;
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
