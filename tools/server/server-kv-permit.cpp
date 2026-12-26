#include "server-kv-permit.h"

#include <atomic>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <stddef.h>

#include "server-common.h"

#if defined(__linux__)
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <linux/futex.h>
#include <syscall.h>
#include <sched.h>
#include <signal.h>
#endif

namespace {

constexpr uint32_t KV_PERMIT_MAGIC     = 0x5250564b; // 'KVPR'
constexpr uint32_t KV_PERMIT_VERSION   = 1;
constexpr int      KV_PERMIT_MAX_SLOTS = 512;

// shared table, fixed capacity so generations with different slot counts share a layout
struct kv_permit_table_header {
    uint32_t magic;
    uint32_t version;
    uint32_t reserved; // unused, kept for table layout stability
    uint32_t pad;
};

struct kv_permit_table_slot {
    uint32_t futex;       // wake hint only, never a source of truth
    uint32_t held_pid;    // informational holder pid
    uint64_t next_ticket; // atomic fetch_add ticket source
    uint32_t pad0;
    uint32_t pad1;
};

static_assert(sizeof(kv_permit_table_header) == 16, "header size");
static_assert(sizeof(kv_permit_table_slot)   == 24, "slot size");

// ticket FIFO record, fixed size so a record can be updated in place
struct kv_ticket_rec {
    uint64_t ticket;
    uint32_t pid;
    uint32_t state; // 0 pending, 1 done, 2 pruned
    uint64_t starttime;
    uint32_t pad0;
    uint32_t pad1;
};

static_assert(sizeof(kv_ticket_rec) == 32, "ticket record size");
constexpr size_t TICKET_OFF_STATE = offsetof(kv_ticket_rec, state);

constexpr uint32_t TICKET_PENDING = 0;
constexpr uint32_t TICKET_DONE    = 1;
constexpr uint32_t TICKET_PRUNED  = 2;

// bounded recheck backstop: kernel sleep with a recheck floor, not zero-polling
constexpr int64_t KV_PERMIT_BACKSTOP_US = 500 * 1000;

// the holder compacts the ticket file past this many records
constexpr int64_t KV_TICKET_COMPACT_RECORDS = 256;

int futex_wait(uint32_t * addr, uint32_t expected, int64_t timeout_us) {
#if defined(__linux__)
    struct timespec ts;
    ts.tv_sec  = (time_t) (timeout_us / 1000000);
    ts.tv_nsec = (long) ((timeout_us % 1000000) * 1000);
    return (int) syscall(SYS_futex, addr, FUTEX_WAIT, (int) expected, &ts, nullptr, 0);
#else
    (void) addr; (void) expected; (void) timeout_us;
    return 0;
#endif
}

void futex_wake(uint32_t * addr) {
#if defined(__linux__)
    syscall(SYS_futex, addr, FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
#else
    (void) addr;
#endif
}

// field 22 (starttime) of /proc/<pid>/stat, the comm field may hold spaces and parens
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

// PID-reuse-safe liveness: alive and the start time still matches the ticket, a reused
// pid has a different start time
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

struct server_kv_permit_pool::impl {
#if defined(__linux__)
    std::string dir;
    std::string tag; // "cpu" or "worker"
    bool strict = false;
    std::vector<int> cpus;
    int n_slots = 0;

    int  table_fd   = -1;
    void * table_map = nullptr;
    size_t table_size = 0;
    kv_permit_table_header * header = nullptr;
    kv_permit_table_slot * slots    = nullptr;

    std::vector<int> lock_fd;
    std::vector<std::string> ticket_path;
    std::vector<uint64_t> held_ticket;
    std::unique_ptr<std::mutex[]> mutex;

    uint64_t self_start = 0;
    pid_t self_pid = 0;

    // per-process shutdown, the shared table must not carry it across generations
    std::atomic<bool> shutdown_local{false};

    bool ok = false;

    int open_file(const std::string & path) {
        return open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    }

    std::string slot_name(int i) const {
        if (cpus.empty()) {
            return tag + std::to_string(i);
        }
        return tag + std::to_string(cpus[i]);
    }

    void init(const std::string & dir_, const std::string & tag_, const std::vector<int> & cpus_, bool strict_, int n_permits) {
        dir = dir_;
        tag = tag_;
        cpus = cpus_;
        strict = strict_;
        n_slots = n_permits;
        if (n_slots <= 0 || n_slots > KV_PERMIT_MAX_SLOTS) {
            return;
        }
        std::string coord = dir + "/.kv-permits";
        if (mkdir(coord.c_str(), 0755) != 0 && errno != EEXIST) {
            SRV_ERR("kv permit: cannot create %s: %s\n", coord.c_str(), strerror(errno));
            return;
        }
        dir = coord;

        self_pid   = getpid();
        self_start = proc_starttime(self_pid);

        // the table is idempotent and never unlinked, a new generation re-opens the same inode
        table_fd = open_file(dir + "/table");
        if (table_fd < 0) {
            SRV_ERR("kv permit: cannot open table: %s\n", strerror(errno));
            return;
        }
        table_size = sizeof(kv_permit_table_header) + (size_t) KV_PERMIT_MAX_SLOTS * sizeof(kv_permit_table_slot);
        if (ftruncate(table_fd, (off_t) table_size) != 0) {
            SRV_ERR("kv permit: cannot size table: %s\n", strerror(errno));
            return;
        }
        table_map = mmap(nullptr, table_size, PROT_READ | PROT_WRITE, MAP_SHARED, table_fd, 0);
        if (table_map == MAP_FAILED) {
            table_map = nullptr;
            SRV_ERR("kv permit: cannot mmap table: %s\n", strerror(errno));
            return;
        }
        header = (kv_permit_table_header *) table_map;
        slots  = (kv_permit_table_slot *) ((char *) table_map + sizeof(kv_permit_table_header));

        if (header->magic != KV_PERMIT_MAGIC) {
            header->magic   = KV_PERMIT_MAGIC;
            header->version = KV_PERMIT_VERSION;
            for (int i = 0; i < KV_PERMIT_MAX_SLOTS; i++) {
                slots[i] = kv_permit_table_slot{0, 0, 0, 0, 0};
            }
        }

        lock_fd.assign(n_slots, -1);
        ticket_path.assign(n_slots, std::string());
        held_ticket.assign(n_slots, UINT64_MAX);
        mutex = std::make_unique<std::mutex[]>(n_slots);
        for (int i = 0; i < n_slots; i++) {
            std::string name = slot_name(i);
            // lock files are never unlinked or recreated while active
            lock_fd[i] = open_file(dir + "/" + name + ".lock");
            if (lock_fd[i] < 0) {
                SRV_ERR("kv permit: cannot open %s.lock: %s\n", name.c_str(), strerror(errno));
                return;
            }
            ticket_path[i] = dir + "/" + name + ".tickets";
        }
        ok = true;
    }

    void cleanup() {
        for (int fd : lock_fd) {
            if (fd >= 0) {
                close(fd);
            }
        }
        lock_fd.clear();
        if (table_map && table_map != MAP_FAILED) {
            munmap(table_map, table_size);
        }
        table_map = nullptr;
        if (table_fd >= 0) {
            close(table_fd);
        }
        table_fd = -1;
        ok = false;
    }

    uint64_t next_ticket(int i) {
        return __atomic_fetch_add(&slots[i].next_ticket, 1, __ATOMIC_RELAXED);
    }

    void hint_bump(int i) {
        __atomic_fetch_add(&slots[i].futex, 1, __ATOMIC_RELEASE);
        futex_wake(&slots[i].futex);
    }

    // ticket file helpers require mutex[i] to be held
    long long append_ticket_locked(int i, uint64_t ticket) {
        int fd = open(ticket_path[i].c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) {
            return -1;
        }
        struct stat st;
        long long off = fstat(fd, &st) == 0 ? st.st_size : -1;
        kv_ticket_rec rec{ticket, (uint32_t) self_pid, TICKET_PENDING, self_start, 0, 0};
        ssize_t w = write(fd, &rec, sizeof(rec));
        close(fd);
        return w == (ssize_t) sizeof(rec) ? off : -1;
    }

    // set the state of one ticket in place, -1 when the record is gone (compacted away)
    long long set_ticket_state_locked(int i, uint64_t ticket, uint32_t state) {
        int fd = open(ticket_path[i].c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            return -1;
        }
        struct stat st;
        long long found = -1;
        if (fstat(fd, &st) == 0) {
            long long n = st.st_size / (long long) sizeof(kv_ticket_rec);
            for (long long r = n - 1; r >= 0; r--) {
                kv_ticket_rec rec;
                if (pread(fd, &rec, sizeof(rec), r * (long long) sizeof(kv_ticket_rec)) != (ssize_t) sizeof(rec)) {
                    continue;
                }
                if (rec.ticket == ticket) {
                    found = r;
                    break;
                }
            }
        }
        if (found >= 0) {
            ssize_t wr = pwrite(fd, &state, sizeof(state), found * (long long) sizeof(kv_ticket_rec) + TICKET_OFF_STATE);
            (void) wr;
        }
        close(fd);
        return found;
    }

    // 1 when my ticket is the lowest live pending ticket in the slot, 0 when others are
    // ahead, -1 when my record is gone, dead tickets are pruned in place
    int i_am_head_locked(int i, uint64_t ticket) {
        int fd = open(ticket_path[i].c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            return false;
        }
        struct stat st;
        bool have = false;
        uint64_t head_ticket = 0;
        bool mine_seen = false;
        if (fstat(fd, &st) == 0) {
            long long n = st.st_size / (long long) sizeof(kv_ticket_rec);
            for (long long r = 0; r < n; r++) {
                kv_ticket_rec rec;
                if (pread(fd, &rec, sizeof(rec), r * (long long) sizeof(kv_ticket_rec)) != (ssize_t) sizeof(rec)) {
                    continue;
                }
                if (rec.state != TICKET_PENDING) {
                    continue;
                }
                if (rec.pid == (uint32_t) self_pid && rec.starttime == self_start) {
                    mine_seen = true;
                }
                if (!pid_alive_with_starttime((pid_t) rec.pid, rec.starttime)) {
                    uint32_t pruned = TICKET_PRUNED;
                    ssize_t wr = pwrite(fd, &pruned, sizeof(pruned), r * (long long) sizeof(kv_ticket_rec) + TICKET_OFF_STATE);
                    (void) wr;
                    continue;
                }
                if (!have || rec.ticket < head_ticket) {
                    have = true;
                    head_ticket = rec.ticket;
                }
            }
        }
        close(fd);
        if (!mine_seen) {
            return -1;
        }
        return have && head_ticket == ticket ? 1 : 0;
    }

    // called with the slot's flock held, rewrites the FIFO past
    // KV_TICKET_COMPACT_RECORDS records keeping live pending tickets, an appender that
    // lost its record re-appends it when the head check reports it gone
    void compact_locked(int i) {
        int fd = open(ticket_path[i].c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            return;
        }
        struct stat st;
        if (fstat(fd, &st) != 0 || st.st_size / (long long) sizeof(kv_ticket_rec) < KV_TICKET_COMPACT_RECORDS) {
            close(fd);
            return;
        }
        std::string live;
        long long n = st.st_size / (long long) sizeof(kv_ticket_rec);
        for (long long r = 0; r < n; r++) {
            kv_ticket_rec rec;
            if (pread(fd, &rec, sizeof(rec), r * (long long) sizeof(kv_ticket_rec)) != (ssize_t) sizeof(rec)) {
                continue;
            }
            if (rec.state != TICKET_PENDING || !pid_alive_with_starttime((pid_t) rec.pid, rec.starttime)) {
                continue;
            }
            live.append((const char *) &rec, sizeof(rec));
        }
        if (ftruncate(fd, 0) == 0 && !live.empty()) {
            ssize_t wr = pwrite(fd, live.data(), live.size(), 0);
            (void) wr;
        }
        close(fd);
    }

    bool do_acquire(int i, bool blocking, const std::atomic<bool> * abort) {
        if (!ok) {
            return true; // coordination unavailable, do not block the caller
        }
        if (shutdown_local.load(std::memory_order_acquire) || (abort && abort->load(std::memory_order_relaxed))) {
            return false;
        }

        uint64_t ticket;
        {
            std::lock_guard<std::mutex> lk(mutex[i]);
            ticket = next_ticket(i);
            if (append_ticket_locked(i, ticket) < 0) {
                return false;
            }
        }

        for (;;) {
            if (shutdown_local.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> lk(mutex[i]);
                set_ticket_state_locked(i, ticket, TICKET_PRUNED);
                return false;
            }
            if (abort && abort->load(std::memory_order_relaxed)) {
                std::lock_guard<std::mutex> lk(mutex[i]);
                set_ticket_state_locked(i, ticket, TICKET_PRUNED);
                return false;
            }
            uint32_t hint = __atomic_load_n(&slots[i].futex, __ATOMIC_ACQUIRE);

            std::unique_lock<std::mutex> lk(mutex[i]);
            const int head = i_am_head_locked(i, ticket);

            if (head < 0) {
                // my record was compacted away: the non-blocking caller retries later,
                // the blocking one re-appends and re-checks
                if (!blocking) {
                    return false;
                }
                if (append_ticket_locked(i, ticket) < 0) {
                    return false;
                }
                lk.unlock();
                continue;
            }

            if (head == 1) {
                if (flock(lock_fd[i], LOCK_EX | LOCK_NB) == 0) {
                    __atomic_store_n(&slots[i].held_pid, (uint32_t) self_pid, __ATOMIC_RELAXED);
                    held_ticket[i] = ticket;
                    hint_bump(i);
                    if (strict && !cpus.empty()) {
                        cpu_set_t set;
                        CPU_ZERO(&set);
                        CPU_SET(cpus[i], &set);
                        if (sched_setaffinity(0, sizeof(set), &set) != 0) {
                            SRV_WRN("kv permit: sched_setaffinity cpu %d: %s\n", cpus[i], strerror(errno));
                        }
                    }
                    // compact under the held flock so no other process rewrites the FIFO
                    compact_locked(i);
                    return true;
                }
                // head but held (lost race): abandon this ticket so it cannot block the
                // re-append, then wait on the hint so a held slot is never busy-spun
                set_ticket_state_locked(i, ticket, TICKET_PRUNED);
                ticket = next_ticket(i);
                if (append_ticket_locked(i, ticket) < 0) {
                    return false;
                }
                lk.unlock();
                futex_wait(&slots[i].futex, hint, KV_PERMIT_BACKSTOP_US);
                continue;
            }

            if (!blocking) {
                set_ticket_state_locked(i, ticket, TICKET_PRUNED);
                return false;
            }

            lk.unlock();
            futex_wait(&slots[i].futex, hint, KV_PERMIT_BACKSTOP_US);
        }
    }
#endif
};

server_kv_permit_pool::server_kv_permit_pool(const std::string & dir,
                                             const std::vector<int> & cpus, bool strict, int n_permits)
    : cpus_(cpus), strict_(strict), n_slots_(n_permits) {
#if defined(__linux__)
    d = new impl();
    d->init(dir, cpus.empty() ? "worker" : "cpu", cpus, strict, n_permits);
    if (!d->ok) {
        n_slots_ = 0;
    }
#else
    d = nullptr;
    n_slots_ = 0;
#endif
}

server_kv_permit_pool::~server_kv_permit_pool() {
#if defined(__linux__)
    if (d) {
        d->cleanup();
        delete d;
    }
#endif
}

bool server_kv_permit_pool::acquire(int slot, const std::atomic<bool> * abort) {
#if defined(__linux__)
    if (!d || slot < 0 || slot >= n_slots_) {
        return true;
    }
    bool r = d->do_acquire(slot, true, abort);
    if (r) {
        n_acquired_.fetch_add(1, std::memory_order_relaxed);
    } else {
        n_deferred_.fetch_add(1, std::memory_order_relaxed);
    }
    return r;
#else
    return true;
#endif
}

bool server_kv_permit_pool::try_acquire(int slot, const std::atomic<bool> * abort) {
#if defined(__linux__)
    if (!d || slot < 0 || slot >= n_slots_) {
        return true;
    }
    bool r = d->do_acquire(slot, false, abort);
    if (r) {
        n_acquired_.fetch_add(1, std::memory_order_relaxed);
    } else {
        n_deferred_.fetch_add(1, std::memory_order_relaxed);
    }
    return r;
#else
    return true;
#endif
}

void server_kv_permit_pool::release(int slot) {
#if defined(__linux__)
    if (!d || slot < 0 || slot >= n_slots_) {
        return;
    }
    std::lock_guard<std::mutex> lk(d->mutex[slot]);
    // mark the ticket done so the next waiter is admitted
    if (d->held_ticket[slot] != UINT64_MAX) {
        d->set_ticket_state_locked(slot, d->held_ticket[slot], TICKET_DONE);
        d->held_ticket[slot] = UINT64_MAX;
    }
    __atomic_store_n(&d->slots[slot].held_pid, 0, __ATOMIC_RELAXED);
    // unlock before the wake hint: a woken waiter must find the flock free and its
    // ticket the head (rev E 4: flock UN before hint update + FUTEX_WAKE)
    flock(d->lock_fd[slot], LOCK_UN);
    d->hint_bump(slot);
#else
    (void) slot;
#endif
}

void server_kv_permit_pool::shutdown() {
#if defined(__linux__)
    if (!d || !d->ok) {
        return;
    }
    // per-process flag, parked waiters of this pool re-check and exit, other
    // generations sharing the dir are unaffected
    d->shutdown_local.store(true, std::memory_order_release);
    for (int i = 0; i < n_slots_; i++) {
        d->hint_bump(i);
    }
#endif
}