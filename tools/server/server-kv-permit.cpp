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
#include <thread>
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
constexpr uint32_t KV_PERMIT_VERSION   = 2;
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
    uint64_t released_ticket; // 0 = none, otherwise ticket + 1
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
    std::vector<std::thread::id> held_thread;
    std::unique_ptr<std::mutex[]> mutex;
    std::mutex table_mutex;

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
            SRV_ERR("kv permit: invalid slot count %d, coordination disabled\n", n_slots);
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

        if (!lock_table(true)) {
            return;
        }
        if (header->magic != KV_PERMIT_MAGIC) {
            for (int i = 0; i < KV_PERMIT_MAX_SLOTS; i++) {
                slots[i] = kv_permit_table_slot{0, 0, 0, 0};
            }
            __atomic_store_n(&header->version, KV_PERMIT_VERSION, __ATOMIC_RELEASE);
            __atomic_store_n(&header->magic, KV_PERMIT_MAGIC, __ATOMIC_RELEASE);
        } else if (header->version == 1) {
            for (int i = 0; i < KV_PERMIT_MAX_SLOTS; i++) {
                __atomic_store_n(&slots[i].released_ticket, 0, __ATOMIC_RELAXED);
            }
            __atomic_store_n(&header->version, KV_PERMIT_VERSION, __ATOMIC_RELEASE);
        }
        unlock_table();
        if (table_fd < 0) {
            return;
        }

        lock_fd.assign(n_slots, -1);
        ticket_path.assign(n_slots, std::string());
        held_ticket.assign(n_slots, UINT64_MAX);
        held_thread.assign(n_slots, std::thread::id());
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
        SRV_INF("kv permit: initialized %s slots=%d dir=%s\n", tag.c_str(), n_slots, dir.c_str());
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

    uint64_t released_marker(int i) {
        if (__atomic_load_n(&header->version, __ATOMIC_ACQUIRE) != KV_PERMIT_VERSION) {
            return 0;
        }
        return __atomic_load_n(&slots[i].released_ticket, __ATOMIC_ACQUIRE);
    }

    enum ticket_update_result {
        TICKET_UPDATE_OK,
        TICKET_UPDATE_MISSING,
        TICKET_UPDATE_INCOMPLETE
    };

    enum head_result {
        HEAD_YES,
        HEAD_NO,
        HEAD_MISSING,
        HEAD_INCOMPLETE
    };

    bool lock_table(bool blocking) {
        if (blocking) {
            table_mutex.lock();
        } else if (!table_mutex.try_lock()) {
            return false;
        }
        if (flock(table_fd, blocking ? LOCK_EX : (LOCK_EX | LOCK_NB)) == 0) {
            return true;
        }
        int lock_error = errno;
        table_mutex.unlock();
        if (lock_error != EWOULDBLOCK && lock_error != EAGAIN) {
            SRV_ERR("kv permit: ticket coordination lock failed: %s\n", strerror(lock_error));
        }
        return false;
    }

    void unlock_table() {
        if (flock(table_fd, LOCK_UN) != 0) {
            SRV_ERR("kv permit: table unlock failed: %s\n", strerror(errno));
            if (close(table_fd) != 0) {
                SRV_ERR("kv permit: table close failed: %s\n", strerror(errno));
            }
            table_fd = -1;
        }
        table_mutex.unlock();
    }

    void close_ticket_fd(int fd) {
        if (close(fd) != 0) {
            SRV_ERR("kv permit: ticket close failed: %s\n", strerror(errno));
        }
    }

    bool write_all(int fd, const void * data, size_t size) {
        const char * p = (const char *) data;
        while (size > 0) {
            ssize_t n = write(fd, p, size);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                return false;
            }
            p += n;
            size -= (size_t) n;
        }
        return true;
    }

    bool sync_directory() {
        int fd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) {
            return false;
        }
        bool synced = fsync(fd) == 0;
        if (close(fd) != 0) {
            synced = false;
        }
        return synced;
    }

    bool ticket_file_aligned(int fd, struct stat & st) {
        if (fstat(fd, &st) != 0) {
            return false;
        }
        off_t aligned = st.st_size / (off_t) sizeof(kv_ticket_rec) * (off_t) sizeof(kv_ticket_rec);
        if (aligned != st.st_size && ftruncate(fd, aligned) != 0) {
            return false;
        }
        st.st_size = aligned;
        return true;
    }

    // ticket file helpers require table_mutex to be held
    long long append_ticket_locked(int i, uint64_t ticket, bool blocking) {
        if (!lock_table(blocking)) {
            return -1;
        }
        int fd = open(ticket_path[i].c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) {
            SRV_ERR("kv permit: cannot open ticket file: %s\n", strerror(errno));
            unlock_table();
            return -1;
        }
        struct stat st;
        long long off = -1;
        bool written = false;
        if (!ticket_file_aligned(fd, st)) {
            SRV_ERR("kv permit: cannot inspect ticket file: %s\n", strerror(errno));
        } else {
            off = st.st_size;
            kv_ticket_rec rec{ticket, (uint32_t) self_pid, TICKET_PENDING, self_start, 0, 0};
            written = write_all(fd, &rec, sizeof(rec));
            if (!written) {
                SRV_ERR("kv permit: cannot append ticket: %s\n", strerror(errno));
                if (ftruncate(fd, off) != 0) {
                    SRV_ERR("kv permit: cannot roll back partial ticket: %s\n", strerror(errno));
                }
            }
        }
        close_ticket_fd(fd);
        unlock_table();
        return written ? off : -1;
    }

    bool rewrite_ticket_state_locked(int i, int fd, const struct stat & st, uint64_t ticket, uint32_t state) {
        std::string data;
        long long n = st.st_size / (long long) sizeof(kv_ticket_rec);
        for (long long r = 0; r < n; r++) {
            kv_ticket_rec rec;
            if (pread(fd, &rec, sizeof(rec), r * (long long) sizeof(kv_ticket_rec)) != (ssize_t) sizeof(rec)) {
                return false;
            }
            if (rec.ticket == ticket) {
                rec.state = state;
            }
            data.append((const char *) &rec, sizeof(rec));
        }
        std::string tmp = ticket_path[i] + ".update." + std::to_string((int) self_pid) + "." +
                std::to_string((unsigned long long) ticket);
        int out = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (out < 0) {
            return false;
        }
        bool written = write_all(out, data.data(), data.size());
        if (fsync(out) != 0) {
            written = false;
        }
        if (close(out) != 0) {
            written = false;
        }
        if (written && rename(tmp.c_str(), ticket_path[i].c_str()) == 0) {
            if (!sync_directory()) {
                SRV_ERR("kv permit: ticket directory sync failed: %s\n", strerror(errno));
            }
            return true;
        }
        unlink(tmp.c_str());
        return false;
    }

    ticket_update_result set_ticket_state_locked(int i, uint64_t ticket, uint32_t state, bool blocking) {
        if (!lock_table(blocking)) {
            return TICKET_UPDATE_INCOMPLETE;
        }
        int fd = open(ticket_path[i].c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            unlock_table();
            return TICKET_UPDATE_INCOMPLETE;
        }
        ticket_update_result result = TICKET_UPDATE_INCOMPLETE;
        struct stat st;
        if (ticket_file_aligned(fd, st)) {
            long long n = st.st_size / (long long) sizeof(kv_ticket_rec);
            bool found = false;
            for (long long r = n - 1; r >= 0; r--) {
                kv_ticket_rec rec;
                if (pread(fd, &rec, sizeof(rec), r * (long long) sizeof(kv_ticket_rec)) != (ssize_t) sizeof(rec)) {
                    close_ticket_fd(fd);
                    unlock_table();
                    return TICKET_UPDATE_INCOMPLETE;
                }
                if (rec.ticket == ticket) {
                    found = true;
                    ssize_t wr = pwrite(fd, &state, sizeof(state), r * (long long) sizeof(kv_ticket_rec) + TICKET_OFF_STATE);
                    if (wr == (ssize_t) sizeof(state)) {
                        result = TICKET_UPDATE_OK;
                    } else {
                        result = rewrite_ticket_state_locked(i, fd, st, ticket, state) ? TICKET_UPDATE_OK : TICKET_UPDATE_INCOMPLETE;
                    }
                    break;
                }
            }
            if (!found) {
                result = TICKET_UPDATE_MISSING;
            }
        }
        close_ticket_fd(fd);
        unlock_table();
        return result;
    }

    // A complete scan can prove a record missing. Any I/O failure is incomplete.
    head_result i_am_head_locked(int i, uint64_t ticket, bool blocking) {
        if (!lock_table(blocking)) {
            return HEAD_INCOMPLETE;
        }
        int fd = open(ticket_path[i].c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            unlock_table();
            return HEAD_INCOMPLETE;
        }
        head_result result = HEAD_INCOMPLETE;
        struct stat st;
        bool have = false;
        uint64_t head_ticket = 0;
        bool mine_seen = false;
        uint64_t released = released_marker(i);
        if (ticket_file_aligned(fd, st)) {
            long long n = st.st_size / (long long) sizeof(kv_ticket_rec);
            for (long long r = 0; r < n; r++) {
                kv_ticket_rec rec;
                if (pread(fd, &rec, sizeof(rec), r * (long long) sizeof(kv_ticket_rec)) != (ssize_t) sizeof(rec)) {
                    close_ticket_fd(fd);
                    unlock_table();
                    return HEAD_INCOMPLETE;
                }
                if (rec.state != TICKET_PENDING) {
                    continue;
                }
                if (rec.ticket == ticket && rec.pid == (uint32_t) self_pid && rec.starttime == self_start) {
                    mine_seen = true;
                }
                if (released != 0 && rec.ticket + 1 == released) {
                    continue;
                }
                if (!pid_alive_with_starttime((pid_t) rec.pid, rec.starttime)) {
                    uint32_t pruned = TICKET_PRUNED;
                    ssize_t wr = pwrite(fd, &pruned, sizeof(pruned), r * (long long) sizeof(kv_ticket_rec) + TICKET_OFF_STATE);
                    if (wr != (ssize_t) sizeof(pruned)) {
                        close_ticket_fd(fd);
                        unlock_table();
                        return HEAD_INCOMPLETE;
                    }
                    continue;
                }
                if (!have || rec.ticket < head_ticket) {
                    have = true;
                    head_ticket = rec.ticket;
                }
            }
            if (!mine_seen) {
                result = HEAD_MISSING;
            } else {
                result = have && head_ticket == ticket ? HEAD_YES : HEAD_NO;
            }
        }
        close_ticket_fd(fd);
        unlock_table();
        return result;
    }

    // Atomic replacement keeps the original FIFO intact if compaction is interrupted.
    void compact_locked(int i) {
        if (!lock_table(false)) {
            return;
        }
        int fd = open(ticket_path[i].c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            unlock_table();
            return;
        }
        struct stat st;
        if (!ticket_file_aligned(fd, st) || st.st_size / (long long) sizeof(kv_ticket_rec) < KV_TICKET_COMPACT_RECORDS) {
            close_ticket_fd(fd);
            unlock_table();
            return;
        }
        std::string live;
        long long n = st.st_size / (long long) sizeof(kv_ticket_rec);
        uint64_t released = released_marker(i);
        for (long long r = 0; r < n; r++) {
            kv_ticket_rec rec;
            if (pread(fd, &rec, sizeof(rec), r * (long long) sizeof(kv_ticket_rec)) != (ssize_t) sizeof(rec)) {
                close_ticket_fd(fd);
                unlock_table();
                return;
            }
            if (rec.state == TICKET_PENDING && pid_alive_with_starttime((pid_t) rec.pid, rec.starttime) &&
                    (released == 0 || rec.ticket + 1 != released)) {
                live.append((const char *) &rec, sizeof(rec));
            }
        }
        std::string tmp = ticket_path[i] + ".compact." + std::to_string((int) self_pid) + "." +
                std::to_string((unsigned long long) slots[i].next_ticket);
        int out = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (out >= 0) {
            bool written = write_all(out, live.data(), live.size());
            if (fsync(out) != 0) {
                written = false;
            }
            if (close(out) != 0) {
                written = false;
            }
            if (written && rename(tmp.c_str(), ticket_path[i].c_str()) == 0) {
                if (!sync_directory()) {
                    SRV_ERR("kv permit: ticket directory sync failed: %s\n", strerror(errno));
                }
                tmp.clear();
            }
        }
        if (!tmp.empty()) {
            unlink(tmp.c_str());
        }
        close_ticket_fd(fd);
        unlock_table();
    }

    void report_ticket_update_error(int i, uint64_t ticket, ticket_update_result result) {
        if (result != TICKET_UPDATE_OK) {
            SRV_ERR("kv permit: ticket update failed slot=%d ticket=%llu: %s\n", i,
                    (unsigned long long) ticket, result == TICKET_UPDATE_MISSING ? "record missing" : "scan or write incomplete");
        }
    }

    bool do_acquire(int i, bool blocking, const std::atomic<bool> * abort) {
        if (!ok) {
            return true; // coordination unavailable, do not block the caller
        }
        if (getpid() != self_pid) {
            SRV_ERR("kv permit: inherited pool used after fork: %s\n", "coordination disabled");
            return false;
        }

        uint64_t ticket = 0;
        bool have_ticket = false;
        for (;;) {
            if (shutdown_local.load(std::memory_order_acquire) || (abort && abort->load(std::memory_order_relaxed))) {
                if (have_ticket) {
                    report_ticket_update_error(i, ticket, set_ticket_state_locked(i, ticket, TICKET_PRUNED, blocking));
                }
                return false;
            }
            uint32_t hint = __atomic_load_n(&slots[i].futex, __ATOMIC_ACQUIRE);

            bool allocate = false;
            {
                std::unique_lock<std::mutex> lk(mutex[i], std::defer_lock);
                if (blocking) {
                    lk.lock();
                } else if (!lk.try_lock()) {
                    return false;
                }
                if (!have_ticket) {
                    if (held_ticket[i] != UINT64_MAX && !blocking) {
                        return false;
                    }
                    ticket = next_ticket(i);
                    allocate = true;
                }
            }
            if (allocate) {
                if (append_ticket_locked(i, ticket, blocking) < 0) {
                    return false;
                }
                have_ticket = true;
            }

            head_result head = i_am_head_locked(i, ticket, blocking);
            if (head == HEAD_INCOMPLETE) {
                report_ticket_update_error(i, ticket, set_ticket_state_locked(i, ticket, TICKET_PRUNED, blocking));
                return false;
            }
            if (head == HEAD_MISSING) {
                if (!blocking) {
                    return false;
                }
                if (append_ticket_locked(i, ticket, true) < 0) {
                    return false;
                }
                continue;
            }

            if (head == HEAD_YES) {
                std::unique_lock<std::mutex> lk(mutex[i], std::defer_lock);
                if (blocking) {
                    lk.lock();
                } else if (!lk.try_lock()) {
                    report_ticket_update_error(i, ticket, set_ticket_state_locked(i, ticket, TICKET_PRUNED, false));
                    return false;
                }
                if (held_ticket[i] != UINT64_MAX || lock_fd[i] < 0) {
                    lk.unlock();
                    report_ticket_update_error(i, ticket, set_ticket_state_locked(i, ticket, TICKET_PRUNED, blocking));
                    return false;
                }
                if (flock(lock_fd[i], LOCK_EX | LOCK_NB) == 0) {
                    __atomic_store_n(&slots[i].held_pid, (uint32_t) self_pid, __ATOMIC_RELAXED);
                    held_ticket[i] = ticket;
                    held_thread[i] = std::this_thread::get_id();
                    lk.unlock();
                    hint_bump(i);
                    if (strict && !cpus.empty()) {
                        cpu_set_t set;
                        CPU_ZERO(&set);
                        CPU_SET(cpus[i], &set);
                        if (sched_setaffinity(0, sizeof(set), &set) != 0) {
                            SRV_WRN("kv permit: sched_setaffinity cpu %d: %s\n", cpus[i], strerror(errno));
                        }
                    }
                    compact_locked(i);
                    return true;
                }
                int lock_error = errno;
                lk.unlock();
                if (lock_error != EWOULDBLOCK && lock_error != EAGAIN) {
                    SRV_ERR("kv permit: flock failed slot=%d: %s\n", i, strerror(lock_error));
                    report_ticket_update_error(i, ticket, set_ticket_state_locked(i, ticket, TICKET_PRUNED, blocking));
                    return false;
                }
                ticket_update_result pruned = set_ticket_state_locked(i, ticket, TICKET_PRUNED, blocking);
                report_ticket_update_error(i, ticket, pruned);
                if (pruned != TICKET_UPDATE_OK && pruned != TICKET_UPDATE_MISSING) {
                    return false;
                }
                if (!blocking) {
                    return false;
                }
                have_ticket = false;
                ticket = next_ticket(i);
                if (append_ticket_locked(i, ticket, true) < 0) {
                    return false;
                }
                have_ticket = true;
                futex_wait(&slots[i].futex, hint, KV_PERMIT_BACKSTOP_US);
                continue;
            }

            if (!blocking) {
                report_ticket_update_error(i, ticket, set_ticket_state_locked(i, ticket, TICKET_PRUNED, blocking));
                return false;
            }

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
    SRV_WRN("kv permit: coordination unavailable on this platform, permits are not enforced\n");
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
    if (!d || slot < 0 || slot >= n_slots_ || getpid() != d->self_pid) {
        return;
    }
    std::unique_lock<std::mutex> lk(d->mutex[slot]);
    if (d->held_ticket[slot] == UINT64_MAX || d->held_thread[slot] != std::this_thread::get_id()) {
        return;
    }
    uint64_t ticket = d->held_ticket[slot];
    __atomic_store_n(&d->slots[slot].released_ticket, ticket + 1, __ATOMIC_RELEASE);
    lk.unlock();
    d->report_ticket_update_error(slot, ticket, d->set_ticket_state_locked(slot, ticket, TICKET_DONE, true));
    lk.lock();
    if (d->held_ticket[slot] != ticket || d->held_thread[slot] != std::this_thread::get_id()) {
        return;
    }
    // unlock before the wake hint: a woken waiter must find the flock free and its
    // ticket the head (rev E 4: flock UN before hint update + FUTEX_WAKE)
    if (flock(d->lock_fd[slot], LOCK_UN) != 0) {
        int unlock_error = errno;
        SRV_ERR("kv permit: unlock failed slot=%d: %s\n", slot, strerror(unlock_error));
        if (close(d->lock_fd[slot]) != 0) {
            SRV_ERR("kv permit: lock close failed slot=%d: %s\n", slot, strerror(errno));
        }
        d->lock_fd[slot] = -1;
    }
    d->held_ticket[slot] = UINT64_MAX;
    d->held_thread[slot] = std::thread::id();
    __atomic_store_n(&d->slots[slot].held_pid, 0, __ATOMIC_RELAXED);
    d->hint_bump(slot);
#else
    (void) slot;
#endif
}

void server_kv_permit_pool::shutdown() {
#if defined(__linux__)
    if (!d || !d->ok || getpid() != d->self_pid) {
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