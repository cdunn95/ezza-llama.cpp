#include "server-cache-disk.h"

#include "common.h"
#include "hash/hash.h"
#include "llama.h"
#include "log.h"
#include "mtmd.h"

#include "../../src/llama-ext.h" // llama_state_seq_compat_id

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <system_error>
#include <utility>

#ifdef _WIN32
# include <windows.h>
# include <io.h>
# include <process.h>
#else
# include <fcntl.h>
# include <signal.h>
# include <sys/stat.h>
# include <sys/statvfs.h>
# include <unistd.h>
#endif

//
// server_prompt_cache_disk
//

namespace fs = std::filesystem;

static const char * FILE_EXT = ".cache";

static bool is_hex_digit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

// {16 hex}-{32 hex}.cache, of any compat id, other files in the directory are left alone
static bool is_file_name(const std::string & name) {
    static constexpr size_t len_body = 16 + 1 + 32;
    static constexpr size_t len_ext  = 6; // ".cache"

    if (name.size() != len_body + len_ext) {
        return false;
    }

    for (size_t i = 0; i < len_body; i++) {
        if (i == 16) {
            if (name[i] != '-') {
                return false;
            }
        } else if (!is_hex_digit(name[i])) {
            return false;
        }
    }

    return name.substr(len_body) == FILE_EXT;
}

// one trailing numeric dot-part of a tmp name, the writer's pid or the id of one write
static bool parse_uint_part(const std::string & part, uint64_t & out) {
    if (part.empty() || part.size() > 19) {
        return false;
    }

    uint64_t value = 0;

    for (const char c : part) {
        value = value * 10 + (uint64_t) (c - '0');
    }

    out = value;

    return true;
}

// the writer names tmps "{name}.cache.{pid}.{id}.tmp": the two trailing numeric dot-parts are the
// pid of the writer and the id of this write, the rest is the name of the cache file. One parser
// for every user of the format, a name that does not fit it is not a tmp of this cache
struct tmp_name_parts {
    int64_t pid;
    uint64_t id;
};

static bool parse_tmp_name(const std::string & name, tmp_name_parts & out) {
    static constexpr size_t len_tmp = 4; // ".tmp"

    // the suffix is checked, not just cut: a name that does not end in it is never a tmp of this
    // cache and never a candidate for removal, whatever its body looks like
    if (name.size() <= len_tmp || name.compare(name.size() - len_tmp, len_tmp, ".tmp") != 0) {
        return false;
    }

    std::string stem = name.substr(0, name.size() - len_tmp);

    uint64_t id  = 0;
    uint64_t pid = 0;
    int n_parts = 0;

    for (int i = 0; i < 2; ++i) {
        const size_t dot = stem.rfind('.');

        if (dot == std::string::npos || dot + 1 == stem.size()
                || stem.find_first_not_of("0123456789", dot + 1) != std::string::npos) {
            break;
        }

        uint64_t value = 0;

        if (!parse_uint_part(stem.substr(dot + 1), value)) {
            return false;
        }

        if (i == 0) {
            id = value;
        } else {
            pid = value;
        }

        stem.erase(dot);
        n_parts++;
    }

    // a tmp with fewer parts than the writer makes is not one of this cache, it is left alone
    if (n_parts != 2 || !is_file_name(stem)) {
        return false;
    }

    out.pid = (int64_t) pid;
    out.id  = id;

    return true;
}

// is_file_name with the two trailing numeric dot-parts of the writer
static bool is_file_name_tmp(const std::string & name) {
    tmp_name_parts parts;

    return parse_tmp_name(name, parts);
}

// a tmp file older than this is not charged to the used size, it is not being written any more.
// Age is not proof that its writer is gone, the sweep of the orphan tmps proves that from the pid
static const int64_t TMP_MAX_AGE_US = 10 * 1000 * 1000;

// the delay between two sweeps of the orphan tmp files. Scanning the directory on every commit
// would put a readdir and an lstat per entry on the write path, this bounds that cost. The first
// sweep runs at once, it is the one that reclaims what a crash left, the interval only bounds how
// long an orphan of another process stays on disk
static const int64_t TMP_SWEEP_INTERVAL_US = 60 * 1000 * 1000;

// the tmp names one write tries before it gives up: a name already on disk belongs to another
// writer, the next id of this process is used instead
static const int TMP_OPEN_ATTEMPTS = 8;

// the delay before a suspect file a sweep could not reclaim is tried again. The first sweep runs
// as soon as a suspect appears, this bounds only the retries of one that stays
static const int64_t SUSPECT_SWEEP_RETRY_US = 60 * 1000 * 1000;

// the largest batch a writer thread takes per lock cycle. It matches the writer thread cap of
// the constructor, std::max(1, std::min(8, params.io_threads)): with one writer thread a long
// batch is the only thing between a queued handoff and its run. A smaller bound hands control
// back to the loop sooner, a larger one amortizes the lock cycles over more jobs
static const size_t WRITER_SLICE_MAX = 8;

static int current_pid() {
#ifdef _WIN32
    return _getpid();
#else
    return getpid();
#endif
}

// true while the writer of a tmp can still be running. A pid that cannot be resolved counts as
// alive: keeping a tmp costs disk space, removing one under a live writer costs the write
static bool pid_alive(int64_t pid) {
    // no pid a writer of this cache could have had, it is no proof of death. The upper bound keeps
    // the cast below from wrapping a huge value onto a small one, which could name another process
    if (pid <= 0 || pid > ((int64_t) 1 << 31) - 1) {
        return true;
    }

#ifdef _WIN32
    const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD) pid);

    if (h != nullptr) {
        CloseHandle(h);

        return true;
    }

    // a pid that is gone reports ERROR_INVALID_PARAMETER, any other failure proves nothing
    return GetLastError() != ERROR_INVALID_PARAMETER;
#else
    return kill((pid_t) pid, 0) == 0 || errno != ESRCH;
#endif
}

// the tmp ids of this process, shared by every one of its cache objects. Two objects write the
// same prompt and a per-object counter would hand them the same tmp name
static std::mutex g_tmp_inflight_mtx;
static std::set<uint64_t> g_tmp_inflight;

static void tmp_inflight_add(uint64_t id) {
    std::lock_guard<std::mutex> lk(g_tmp_inflight_mtx);

    g_tmp_inflight.insert(id);
}

static void tmp_inflight_remove(uint64_t id) {
    std::lock_guard<std::mutex> lk(g_tmp_inflight_mtx);

    g_tmp_inflight.erase(id);
}

static bool tmp_inflight_has(uint64_t id) {
    std::lock_guard<std::mutex> lk(g_tmp_inflight_mtx);

    return g_tmp_inflight.count(id) != 0;
}

// holds a tmp id in the in-flight set for the scope it lives in
class tmp_id_guard {
    public:
        tmp_id_guard() = default;

        ~tmp_id_guard() {
            release();
        }

        void acquire(uint64_t id_) {
            id   = id_;
            held = true;

            tmp_inflight_add(id_);
        }

        void release() {
            if (held) {
                held = false;

                tmp_inflight_remove(id);
            }
        }

        tmp_id_guard(const tmp_id_guard &) = delete;
        tmp_id_guard & operator=(const tmp_id_guard &) = delete;

    private:
        uint64_t id   = 0;
        bool held = false;
};

// the id of the next tmp file of this process
static std::atomic<uint64_t> g_next_tmp_id { 0 };

// CRC32, ISO-HDLC, slicing by 8, the tables are built at load time so the readers and writers need no synchronization
static const auto CRC_TABLE = [] {
    std::array<std::array<uint32_t, 256>, 8> table{};

    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int j = 0; j < 8; j++) {
            c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
        }
        table[0][i] = c;
    }

    for (int k = 1; k < 8; k++) {
        for (uint32_t i = 0; i < 256; i++) {
            table[k][i] = (table[k - 1][i] >> 8) ^ table[0][table[k - 1][i] & 0xff];
        }
    }

    return table;
}();

static uint32_t crc32_update(uint32_t crc, const void * data, size_t len) {
    const uint8_t * p = (const uint8_t *) data;

    crc = ~crc;

    while (len >= 8) {
        crc = CRC_TABLE[7][(crc ^ p[0]) & 0xff] ^
              CRC_TABLE[6][(crc >>  8) & 0xff] ^
              CRC_TABLE[5][(crc >> 16) & 0xff] ^
              CRC_TABLE[4][(crc >> 24)       ] ^
              CRC_TABLE[6][p[1]] ^ CRC_TABLE[5][p[2]] ^ CRC_TABLE[4][p[3]] ^ CRC_TABLE[3][p[4]] ^
              CRC_TABLE[2][p[5]] ^ CRC_TABLE[1][p[6]] ^ CRC_TABLE[0][p[7]];

        p   += 8;
        len -= 8;
    }

    for (size_t i = 0; i < len; i++) {
        crc = CRC_TABLE[0][(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    }

    return ~crc;
}

struct server_cache_disk_crc_error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// an explicit verdict that the file itself cannot be used: a bad magic or version, a header that
// does not add up, tokens that do not match the name. Only this type, server_cache_disk_crc_error
// and server_cache_disk_truncated_error mark a file suspect, no operational failure can mark one
struct server_cache_disk_malformed_error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// the file ended before the section its own header describes. It is a verdict on the file, the
// truncation is in the file and no later retry of the read can undo it
struct server_cache_disk_truncated_error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// the read or the sync failed for a reason outside the file, an I/O error, a stale handle, a
// signal. Nothing is proven about the file by it, the entry is left as it is
struct server_cache_disk_io_error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// the file is there but this process may not read it: an operational failure of the replica, not
// a verdict on the file, another replica may well hold a good copy of the same prompt
struct server_cache_disk_permission_error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// the file is not the one the index describes: the index is stale, the file itself can well be a
// valid newer commit. read() compares against the index, so there it means the index is stale.
// refresh() re-indexes from the directory and meets it too when the file is replaced between the
// stat and the open, so no reader may remove a file on this verdict
struct server_cache_disk_stale_error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// holds the directory lock for the scope it lives in: no caller can return between a successful
// acquire() and the close() that follows, whatever the path out of the scope is. release() gives
// the lock up early, for the one place that must be free again for a call taking it itself
class dir_lock_scope {
    public:
        explicit dir_lock_scope(common_file_lock & lock_) : lock(lock_), held(lock_.acquire()) {}

        dir_lock_scope(common_file_lock & lock_, const std::function<bool()> & keep_waiting)
                : lock(lock_), held(lock_.acquire(keep_waiting)) {}

        ~dir_lock_scope() {
            if (held) {
                lock.close();
            }
        }

        dir_lock_scope(const dir_lock_scope &) = delete;
        dir_lock_scope & operator=(const dir_lock_scope &) = delete;

        bool acquired() const {
            return held;
        }

        void release() {
            if (held) {
                lock.close();
                held = false;
            }
        }

    private:
        common_file_lock & lock;
        bool held = false;
};

// holds the budget claims of one pass and gives them back when it leaves the scope: a claim that
// is never released shrinks the shared budget of every replica until this process dies
struct claim_list {
    // the budget is part of the object. A list that does not know it releases nothing when it
    // leaves and the claims it held shrink the shared budget until this process dies
    explicit claim_list(server_kv_budget * budget_) : budget(budget_) {}

    ~claim_list() {
        if (budget) {
            for (const auto & c : claims) {
                budget->release(c);
            }
        }
    }

    void push(server_kv_budget::claim c) {
        claims.push_back(c);
    }

    void reserve(size_t n) {
        claims.reserve(n);
    }

    // reads a claim without giving up ownership, the list keeps it until take()
    const server_kv_budget::claim & peek(size_t i) const {
        return claims[i];
    }

    // hands the claim over, the list does not release it any more. It cannot throw, so a handover
    // leaves the claim owned by exactly one container at every instant
    server_kv_budget::claim take(size_t i) noexcept {
        server_kv_budget::claim res = claims[i];
        claims[i] = server_kv_budget::claim();
        return res;
    }

    claim_list(const claim_list &) = delete;
    claim_list & operator=(const claim_list &) = delete;

    private:
        std::vector<server_kv_budget::claim> claims;
        server_kv_budget * budget = nullptr;
};

static std::string make_name(const std::string & compat, const server_tokens::prompt_hash & hash) {
    static const char hex[] = "0123456789abcdef";

    // half of the hash is enough for a file name
    std::string res = compat + "-";
    for (size_t i = 0; i < hash.size() / 2; i++) {
        res += hex[hash[i] >> 4];
        res += hex[hash[i] & 0xf];
    }
    return res + FILE_EXT;
}

static server_cache_disk_checkpoint make_ckpt_header(const common_prompt_checkpoint & ckpt) {
    server_cache_disk_checkpoint res;

    res.n_tokens  = ckpt.n_tokens;
    res.pos_min   = ckpt.pos_min;
    res.pos_max   = ckpt.pos_max;
    res.size_tgt  = ckpt.data_tgt.size();
    res.size_dft  = ckpt.data_dft.size();
    res.size_spec = ckpt.data_spec.size();

    return res;
}

// an errno of a failed read, mapped to what it proves: a permission problem is not a verdict on
// the file either, both leave the entry as it is and a later read can succeed
[[noreturn]] static void throw_read_error(int err, const char * what) {
    switch (err) {
        case EACCES:
        case EPERM:
            throw server_cache_disk_permission_error(what);
        default:
            throw server_cache_disk_io_error(what);
    }
}

// a short read is not a verdict on the file: the stream error state tells a failed read apart
// from a file that really ended before the section its header describes
static void read_bytes(FILE * f, void * data, size_t size) {
    const bool full = fread(data, 1, size, f) == size;
    const int  err  = full ? 0 : errno;

    if (full) {
        return;
    }

    // the stream error state is what tells the two apart: set means the read failed, clear means
    // the file really ended before the section its header describes
    if (!ferror(f)) {
        throw server_cache_disk_truncated_error("unexpected end of file");
    }

    throw_read_error(err, "the read failed");
}

static void read_bytes_crc(FILE * f, void * data, size_t size, uint32_t & crc) {
    read_bytes(f, data, size);
    crc = crc32_update(crc, data, size);
}

static FILE * open_file(const fs::path & path) {
#ifdef _WIN32
    return _wfopen(path.c_str(), L"rb");
#else
    return fopen(path.c_str(), "rb");
#endif
}

// creates the file and fails with EEXIST when the name is taken: a tmp another writer holds is
// never truncated or reused. Owner only, the file holds the state of a prompt
static void close_fd(int fd) {
#ifdef _WIN32
    _close(fd);
#else
    close(fd);
#endif
}

static int open_file_excl(const fs::path & path) {
#ifdef _WIN32
    return _wopen(path.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
#else
    return open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
#endif
}

// fclose carries a deallocation attribute, it cannot serve as the template argument of the smart
// pointer. The closer keeps the same call and adds no behaviour of its own
struct file_closer {
    void operator()(FILE * f) const {
        std::fclose(f);
    }
};

using file_ptr = std::unique_ptr<FILE, file_closer>;

static bool same_file_identity(const server_cache_disk_file_identity & a, const server_cache_disk_file_identity & b) {
    if (a.size != b.size) {
        return false;
    }
#ifdef _WIN32
    return a.volume_serial == b.volume_serial && a.index_high == b.index_high && a.index_low == b.index_low;
#else
    return a.device == b.device && a.inode == b.inode;
#endif
}

// the same physical file, ignoring its length: a name that still holds this inode is the file
// this write created, whatever it has been written to so far
static bool same_file_instance(const server_cache_disk_file_identity & a, const server_cache_disk_file_identity & b) {
#ifdef _WIN32
    return a.volume_serial == b.volume_serial && a.index_high == b.index_high && a.index_low == b.index_low;
#else
    return a.device == b.device && a.inode == b.inode;
#endif
}

static bool file_identity_from_handle(FILE * f, server_cache_disk_file_identity & identity) {
#ifdef _WIN32
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle((HANDLE) _get_osfhandle(_fileno(f)), &info)) {
        return false;
    }
    identity.size          = ((uint64_t) info.nFileSizeHigh << 32) | info.nFileSizeLow;
    identity.volume_serial = info.dwVolumeSerialNumber;
    identity.index_high    = info.nFileIndexHigh;
    identity.index_low     = info.nFileIndexLow;
#else
    struct stat st;
    if (fstat(fileno(f), &st) != 0) {
        return false;
    }
    identity.size   = st.st_size;
    identity.device = st.st_dev;
    identity.inode  = st.st_ino;
#endif
    return true;
}

static bool file_identity_from_path(const fs::path & path, server_cache_disk_file_identity & identity) {
#ifdef _WIN32
    HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info;
    const bool ok = GetFileInformationByHandle(h, &info) != 0;
    CloseHandle(h);
    if (!ok) {
        return false;
    }
    identity.size          = ((uint64_t) info.nFileSizeHigh << 32) | info.nFileSizeLow;
    identity.volume_serial = info.dwVolumeSerialNumber;
    identity.index_high    = info.nFileIndexHigh;
    identity.index_low     = info.nFileIndexLow;
#else
    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
        return false;
    }
    identity.size   = st.st_size;
    identity.device = st.st_dev;
    identity.inode  = st.st_ino;
#endif
    return true;
}

static bool file_fsync(FILE * f) {
#ifndef _WIN32
    return fsync(fileno(f)) == 0;
#else
    return FlushFileBuffers((HANDLE) _get_osfhandle(_fileno(f))) != 0;
#endif
}

// writes the whole buffer and counts what reached the stream, the caller validates the total
// against the length the header describes: a short count is the only way a truncated file shows
// up before the rename
static bool write_chunk(FILE * f, const void * data, size_t size, size_t & n_written) {
    if (size == 0) {
        return true;
    }

    const size_t n = fwrite(data, 1, size, f);
    n_written += n;

    return n == size;
}

// fsyncs the directory, so the rename that published the file and the removals that made room
// survive a power loss. Without it the atomic-rename protocol proves nothing about durability
static bool dir_fsync(const fs::path & path_dir) {
#ifdef _WIN32
    // no directory handle to sync, FlushFileBuffers on the file covers its metadata
    (void) path_dir;
    return true;
#else
    const int fd = open(path_dir.string().c_str(), O_RDONLY | O_CLOEXEC);

    if (fd < 0) {
        return false;
    }

    const bool res = fsync(fd) == 0;
    close(fd);

    return res;
#endif
}

// unlinks the tmp file of this attempt and only it: the name holds the pid and the id of this
// write, but a name taken over in the meantime is another writer's work and is left alone
static void remove_tmp_owned(const fs::path & path_tmp, const server_cache_disk_file_identity & expected, bool known) {
    std::error_code ec;

    if (known) {
        server_cache_disk_file_identity actual;

        if (!file_identity_from_path(path_tmp, actual) || !same_file_instance(actual, expected)) {
            SRV_TRC(" - keeping '%s', it is not the tmp file this write created\n", path_tmp.string().c_str());
            return;
        }
    }

    fs::remove(path_tmp, ec);
}

// reads the header and the tokens, the file is left at the start of the state
static server_cache_disk_header read_header(FILE * f, const std::string & compat, bool has_mtmd, server_prompt_cache_disk_entry & entry) {
    server_cache_disk_header header;
    read_bytes(f, &header, sizeof(header));

    if (header.magic != server_cache_disk_header().magic || header.version != server_cache_disk_header().version) {
        throw server_cache_disk_malformed_error("unsupported file version");
    }

    const uint64_t size_file = sizeof(header) + header.size_tokens + header.size_main + header.size_drft + header.size_checkpoints;

    if (header.size_tokens % sizeof(llama_token) != 0) {
        throw server_cache_disk_malformed_error("invalid header");
    }

    if (size_file != entry.size) {
        throw server_cache_disk_malformed_error("the header does not add up against the file");
    }

    llama_tokens tokens_data(header.size_tokens / sizeof(llama_token));
    uint32_t crc_tokens = 0;
    read_bytes_crc(f, tokens_data.data(), header.size_tokens, crc_tokens);

    if (crc_tokens != header.crc_tokens) {
        throw server_cache_disk_crc_error("crc mismatch in tokens");
    }

    try {
        entry.tokens = server_tokens::deserialize(tokens_data, has_mtmd);
    } catch (const std::bad_alloc &) {
        throw;
    } catch (const std::exception & e) {
        throw server_cache_disk_malformed_error(e.what());
    }

    if (entry.tokens.size() != header.n_tokens || make_name(compat, entry.tokens.get_hash()) != entry.name) {
        throw server_cache_disk_malformed_error("the tokens do not match the file name");
    }

    // index the fingerprint CRCs: a cross-process dedup can then skip an identical rewrite
    entry.fp_valid       = true;
    entry.fp_tokens      = header.crc_tokens;
    entry.fp_main        = header.crc_main;
    entry.fp_drft        = header.crc_drft;
    entry.fp_checkpoints = header.crc_checkpoints;

    return header;
}

server_prompt_cache_disk::server_prompt_cache_disk(const server_prompt_cache_disk_params & params)
        : params(params), dir(params.dir), compat(params.compat), limit_size(params.limit_size),
          ram_budget(1024ull*1024ull*params.ram_mib), lock((this->dir / ".lock").string()) {
    {
        // the guard closes the lock at the end of this block, the rest of the constructor runs
        // without it: it must not be held across the setup below
        dir_lock_scope dir_lock(lock);

        // the startup snapshot is taken under the lock for a consistent view
        if (!dir_lock.acquired()) {
            SRV_WRN("%s", "failed to lock the disk prompt cache directory, do not share it with another server\n");
        } else {
            refresh();
        }
    }

    t_last_activity = ggml_time_us();

    // M7: P = KV_THREADS when set, else popcount of the range (rev E 3.5)
    const int n_permits = params.kv_threads > 0 ? params.kv_threads : (int) params.kv_cpus.size();
    if (n_permits > 0) {
        permits = std::make_unique<server_kv_permit_pool>(params.dir, params.kv_cpus, params.kv_strict, n_permits);
    }

    // the global staging budget is additional to the per-process ram_budget: every
    // replica registers its staged bytes against the shared cap in the cache dir
    if (params.global_ram_mib > 0) {
        budget = std::make_unique<server_kv_budget>(params.dir, params.global_ram_mib);
    }

    const int n_threads = std::max(1, std::min(8, params.io_threads));
    for (int i = 0; i < n_threads; i++) {
        writers.push_back(std::thread([this] { writer_loop(); }));
    }

    std::lock_guard<std::mutex> lk(mutex);

    const size_t n_usable = std::count_if(entries.begin(), entries.end(), [](const auto & entry) {
        return !entry.tokens.empty();
    });

    SRV_INF("disk prompt cache '%s': %zu prompts, %zu files of other models, %.3f MiB (limit: %.3f MiB)\n",
            this->dir.string().c_str(), n_usable, entries.size() - n_usable, size() / (1024.0 * 1024.0), limit_size / (1024.0 * 1024.0));
}

server_prompt_cache_disk::~server_prompt_cache_disk() {
    drain();
}

void server_prompt_cache_disk::refresh() {
    std::lock_guard<std::mutex> refresh_lock(refresh_mutex);

    entry_list known;
    {
        std::lock_guard<std::mutex> lk(mutex);
        for (const auto & e : entries) {
            server_prompt_cache_disk_entry snapshot;
            snapshot.name        = e.name;
            snapshot.size        = e.size;
            snapshot.identity    = e.identity;
            snapshot.t_used      = e.t_used;
            snapshot.fp_valid    = e.fp_valid;
            snapshot.fp_tokens   = e.fp_tokens;
            snapshot.fp_main     = e.fp_main;
            snapshot.fp_drft     = e.fp_drft;
            snapshot.fp_checkpoints = e.fp_checkpoints;
            snapshot.suspect     = e.suspect;
            snapshot.validated   = e.validated;
            known.push_back(std::move(snapshot));
        }
    }
    entry_list refreshed;

    std::error_code ec;

    // the marker is taken before the scan, replacing the one that was taken after it, so it costs
    // no extra syscall. A file this pass skips was replaced while the scan ran, so the directory
    // moved on after this stamp and the next refresh_if_dir_changed() scans again. Stamping it
    // after the scan records the skipped file as seen and leaves it invisible for as long as the
    // directory stays still
    const auto t_scan = fs::last_write_time(dir, ec);

    // names whose read failed for an operational reason: their index entry is kept as it is,
    // erasing it would hide a healthy file from find() until the directory moves on again
    std::set<std::string> skipped;

    std::error_code ec_scan;
    fs::directory_iterator it_scan(dir, ec_scan);

    // an incomplete scan must not rewrite the index: a directory that could not be opened would
    // otherwise erase every entry. The marker is left alone, so the next refresh_if_dir_changed()
    // scans again
    if (ec_scan) {
        SRV_WRN("failed to scan '%s': %s\n", dir.string().c_str(), ec_scan.message().c_str());
        return;
    }

    for (const auto & file : it_scan) {
        if (!file.is_regular_file(ec)) {
            continue;
        }

        const std::string name = file.path().filename().string();

        // a tmp belongs to a writer that may still be running and an old mtime does not say it is
        // gone. The sweep of a writer thread reclaims it, a read never removes one
        if (is_file_name_tmp(name)) {
            continue;
        }

        if (!is_file_name(name)) {
            continue;
        }

        file_ptr in(open_file(file.path()));
        server_cache_disk_file_identity identity;

        // a file that is gone leaves the index with it. Any other open failure is operational and
        // proves nothing about the file, its entry is kept and the next scan reads it again
        if (!in) {
            if (errno != ENOENT) {
                SRV_WRN("skipping '%s': %s\n", name.c_str(), std::strerror(errno));
                skipped.insert(name);
            }

            continue;
        }

        if (!file_identity_from_handle(in.get(), identity)) {
            SRV_WRN("skipping '%s': the file identity is unavailable\n", name.c_str());
            skipped.insert(name);
            continue;
        }

        server_prompt_cache_disk_entry entry;
        entry.name     = name;
        entry.size     = identity.size;
        entry.identity = identity;
        entry.t_used   = file.last_write_time(ec);

        if (string_starts_with(name, compat + "-")) {
            const auto it = std::find_if(known.begin(), known.end(), [&entry](const auto & cur) {
                return cur.name == entry.name && same_file_identity(cur.identity, entry.identity);
            });

            if (it != known.end()) {
                if (it->suspect) {
                    entry.suspect = true;
                } else {
                    entry.validated = it->validated;
                    entry.fp_valid       = it->fp_valid;
                    entry.fp_tokens      = it->fp_tokens;
                    entry.fp_main        = it->fp_main;
                    entry.fp_drft        = it->fp_drft;
                    entry.fp_checkpoints = it->fp_checkpoints;
                }
                known.erase(it);
                refreshed.push_back(std::move(entry));
                continue;
            }

            try {
                read_header(in.get(), compat, params.has_mtmd, entry);
            } catch (const server_cache_disk_crc_error & e) {
                SRV_WRN("'%s': %s, marking it suspect, the writer reclaims it\n", name.c_str(), e.what());
                {
                    std::lock_guard<std::mutex> lk(mutex);
                    stats.n_crc_errors++;
                }
                entry.tokens  = server_tokens();
                entry.suspect = true;
                refreshed.push_back(std::move(entry));
                continue;
            } catch (const server_cache_disk_malformed_error & e) {
                // an explicit verdict on the file, it cannot be used again
                SRV_WRN("'%s': %s, marking it suspect, the writer reclaims it\n", name.c_str(), e.what());
                entry.tokens  = server_tokens();
                entry.suspect = true;
                refreshed.push_back(std::move(entry));
                continue;
            } catch (const server_cache_disk_truncated_error & e) {
                // the file ended inside a section it claims to hold, the truncation is in the file
                SRV_WRN("'%s': %s, marking it suspect, the writer reclaims it\n", name.c_str(), e.what());
                entry.tokens  = server_tokens();
                entry.suspect = true;
                refreshed.push_back(std::move(entry));
                continue;
            } catch (const std::exception & e) {
                // an operational failure is not a verdict on the file: the entry is kept and the
                // next scan reads it again
                SRV_WRN("skipping '%s': %s\n", name.c_str(), e.what());
                skipped.insert(name);
                continue;
            }
        }

        refreshed.push_back(std::move(entry));
    }

    std::lock_guard<std::mutex> lk(mutex);

    entry_list merged = std::move(refreshed);
    for (auto cur = entries.begin(); cur != entries.end();) {
        auto next = cur;
        ++next;
        const auto old = std::find_if(known.begin(), known.end(), [&](const auto & e) {
            return e.name == cur->name;
        });
        const bool changed = old == known.end() || !same_file_identity(old->identity, cur->identity);
        const auto it = std::find_if(merged.begin(), merged.end(), [&](const auto & e) {
            return e.name == cur->name;
        });

        if (it == merged.end()) {
            // a file this pass could not read is kept in the index: erasing it would hide a
            // healthy file until the directory moves on again
            if (changed || skipped.count(cur->name) > 0) {
                merged.splice(merged.end(), entries, cur);
            } else {
                cur = entries.erase(cur);
                continue;
            }
        } else {
            if (same_file_identity(it->identity, cur->identity)) {
                cur->t_used = std::max(cur->t_used, it->t_used);
            }
            if (same_file_identity(it->identity, cur->identity) || changed) {
                merged.erase(it);
                merged.splice(merged.end(), entries, cur);
            } else {
                cur = entries.erase(cur);
                continue;
            }
        }
        cur = next;
    }

    entries = std::move(merged);
    entries.sort([](const auto & a, const auto & b) {
        return a.t_used < b.t_used;
    });

    // the gate is raised here and not during the scan: a sweep that ran between the verdict and
    // this point would otherwise clear it and leave the suspect it never saw behind
    if (std::any_of(entries.begin(), entries.end(), [](const auto & e) { return e.suspect; })) {
        suspects_pending.store(true);
    }

    dir_mtime = t_scan;
}

// the directory changed since the last scan, another process committed or removed files
bool server_prompt_cache_disk::refresh_if_dir_changed() {
    std::error_code ec;
    const auto t_dir = fs::last_write_time(dir, ec);

    {
        std::lock_guard<std::mutex> lk(mutex);
        if (!ec && t_dir == dir_mtime) {
            return false;
        }
    }

    refresh();

    return true;
}

size_t server_prompt_cache_disk::size() const {
    size_t res = 0;

    for (const auto & entry : entries) {
        res += entry.size;
    }

    return res;
}

server_prompt_cache_disk_stats server_prompt_cache_disk::get_stats() const {
    std::lock_guard<std::mutex> lk(mutex);

    server_prompt_cache_disk_stats res = stats;
    res.n_files = entries.size();
    res.size    = size();
    return res;
}

server_prompt_cache_disk::remove_result server_prompt_cache_disk::remove(const std::string & name, const server_cache_disk_file_identity & expected) {
    std::error_code ec;

    {
        std::lock_guard<std::mutex> lk(mutex);
        const auto it = std::find_if(entries.begin(), entries.end(), [&](const auto & e) {
            return e.name == name;
        });
        if (it == entries.end()) {
            return remove_result::absent;
        }
        if (!same_file_identity(it->identity, expected)) {
            return remove_result::kept;
        }
    }

    server_cache_disk_file_identity actual;
    if (!file_identity_from_path(dir / name, actual) || !same_file_identity(actual, expected)) {
        SRV_TRC(" - keeping '%s', the file on disk is not the one the index describes\n", name.c_str());

        std::lock_guard<std::mutex> lk(mutex);
        entries.remove_if([&](const auto & e) {
            return e.name == name && same_file_identity(e.identity, expected);
        });
        return remove_result::kept;
    }

    fs::remove(dir / name, ec);

    {
        std::lock_guard<std::mutex> lk(mutex);
        entries.remove_if([&](const auto & e) {
            return e.name == name && same_file_identity(e.identity, expected);
        });
    }

    if (ec) {
        // a file another process removed first is not an error, and not an eviction either, nothing
        // was unlinked. The caller reports the rest as one summary line per pass, a read-only
        // directory would otherwise log every victim
        if (ec == std::errc::no_such_file_or_directory) {
            return remove_result::already_gone;
        }

        return remove_result::failed;
    }

    return remove_result::removed;
}

void server_prompt_cache_disk::touch(const std::string & name, const server_cache_disk_file_identity & expected) {
    // the mtime is the recency signal other processes and restarts see: promote the entry
    // there too, otherwise a restore is invisible globally and the LRU order drifts
    const auto t_now = fs::file_time_type::clock::now();
    std::error_code ec;
    fs::last_write_time(dir / name, t_now, ec);

    std::lock_guard<std::mutex> lk(mutex);
    const auto it = std::find_if(entries.begin(), entries.end(), [&](const auto & e) {
        return e.name == name && same_file_identity(e.identity, expected);
    });
    if (it == entries.end()) {
        return;
    }

    it->t_used = t_now;
    entries.splice(entries.end(), entries, it);
}

void server_prompt_cache_disk::mark_suspect(const std::string & name, const server_cache_disk_file_identity & expected) {
    const auto it = std::find_if(entries.begin(), entries.end(), [&](const auto & e) {
        return e.name == name && same_file_identity(e.identity, expected);
    });
    if (it != entries.end()) {
        it->suspect   = true;
        it->validated = false;

        // the gate of reclaim_suspects(): a replica that queues no write has no other trigger
        suspects_pending.store(true);
    }
}

// tool calls can put the last user message several tasks back
static std::list<std::shared_ptr<const common_prompt_checkpoint>> select_checkpoints(const server_prompt & prompt) {
    std::list<std::shared_ptr<const common_prompt_checkpoint>> res;
    if (prompt.checkpoints.empty()) {
        return res;
    }

    // not created by a task, e.g. loaded from a file: nothing is known about them
    const int id_task = prompt.checkpoints.back()->id_task;
    if (id_task == -1) {
        return { prompt.checkpoints.begin(), prompt.checkpoints.end() };
    }

    const common_prompt_checkpoint * ckpt_system = nullptr;
    const common_prompt_checkpoint * ckpt_user   = nullptr;
    for (const auto & ckpt : prompt.checkpoints) {
        if (ckpt->n_tokens <= prompt.n_system) {
            ckpt_system = ckpt.get();
        }
        if (ckpt->n_tokens <= prompt.last_user_pos) {
            ckpt_user = ckpt.get();
        }
    }

    for (const auto & ckpt : prompt.checkpoints) {
        if (ckpt->id_task == id_task || ckpt.get() == ckpt_system || ckpt.get() == ckpt_user) {
            res.push_back(ckpt);
        }
    }

    return res;
}

bool server_prompt_cache_disk::save(server_prompt_cache_state & state) {
    const int64_t t_save0 = server_kv_trace() ? ggml_time_us() : 0;
    const auto & tokens = state.prompt.tokens;

    if (tokens.empty() || !state.data.main || state.data.main->empty()) {
        return false;
    }

    if (tokens.size() < params.min_tokens) {
        std::lock_guard<std::mutex> lk(mutex);
        stats.n_skips_min_tokens++;
        return false;
    }

    write_job job;
    job.prompt_hash = tokens.get_hash();
    job.name        = make_name(compat, job.prompt_hash);

    try {
        job.tokens_data = tokens.serialize();
    } catch (const std::exception & e) {
        SRV_WRN("failed to serialize the prompt: %s\n", e.what());
        return false;
    }

    job.header.n_tokens    = tokens.size();
    job.header.size_tokens = job.tokens_data.size();
    job.header.size_main   = state.data.main->size();
    job.header.size_drft   = state.data.drft ? state.data.drft->size() : 0;

    // only the checkpoints a later prompt can reuse are saved, the rest would bloat the file
    // the checkpoint data is shared with the slot, the writer thread serializes it
    for (const auto & ckpt : select_checkpoints(state.prompt)) {
        job.header.size_checkpoints += sizeof(server_cache_disk_checkpoint) + ckpt->data_tgt.size() + ckpt->data_dft.size() + ckpt->data_spec.size();

        job.checkpoints.push_back(ckpt);
    }

    job.header.n_checkpoints = job.checkpoints.size();

    // the state and checkpoint CRCs are computed by the writer thread
    job.header.crc_tokens = crc32_update(0, job.tokens_data.data(), job.tokens_data.size());

    job.size_file = sizeof(job.header) + job.header.size_tokens + job.header.size_main + job.header.size_drft + job.header.size_checkpoints;

    if (limit_size > 0 && job.size_file > limit_size) {
        std::lock_guard<std::mutex> lk(mutex);
        stats.n_skips_quota++;

        SRV_WRN(" - prompt size %.3f MiB exceeds disk cache size limit %.3f MiB, skipping\n",
                job.size_file / (1024.0 * 1024.0), limit_size / (1024.0 * 1024.0));
        return false;
    }

    if (stopping) {
        return false;
    }

    if (job.size_file > ram_budget) {
        SRV_WRN(" - prompt size %.3f MiB exceeds the write queue budget of %.3f MiB, skipping\n",
                job.size_file / (1024.0 * 1024.0), ram_budget / (1024.0 * 1024.0));

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return false;
    }

    // the snapshot is immutable once extracted, the job shares it instead of copying it
    job.main = state.data.main;
    job.drft = state.data.drft;

    // the global budget is additional: claim this job's MiB against the shared table, fail-fast,
    // a denied job is dropped and the caller keeps the state.
    //
    // The claim runs before the cache mutex: the budget takes a blocking flock on its table, so
    // holding the cache mutex across it would stall every reader, writer and janitor of this
    // process for as long as the lock takes. That is unbounded latency and cache-wide
    // head-of-line blocking. NOT a deadlock. NOT a lock-order inversion.
    server_kv_budget::claim budget_claim;
    if (budget) {
        const size_t job_mib = (job.size_file + (1024ull*1024ull) - 1) / (1024ull*1024ull);
        budget_claim = budget->try_acquire(job_mib);

        if (budget_claim.seq == 0) {
            std::lock_guard<std::mutex> lk(mutex);
            stats.n_writes_dropped++;
            return false;
        }
    }

    // the claim belongs to the queued job, this gives it back on every path that does not queue
    struct claim_release {
        server_kv_budget * budget = nullptr;
        server_kv_budget::claim claim;
        bool owned = true;

        ~claim_release() {
            if (owned && budget) {
                budget->release(claim);
            }
        }
    } claim_release { budget.get(), budget_claim };

    // the claims of the jobs this save() pushes out are released when this function leaves, same
    // reason as the claim above: after the mutex is dropped. The list gives them back on every
    // path, an early return or a throwing one alike. Every exit of the block below that does not
    // queue the job returns before the first push, so nothing collected here is left behind
    claim_list claims_out(budget.get());

    const std::string job_name = job.name; // the job is moved below, the trace needs the name

    {
        std::lock_guard<std::mutex> lk(mutex);

        if (stopping) {
            return false;
        }

        // one job per identity at a time: a pending duplicate is replaced by the newer state,
        // a duplicate whose job is in flight is dropped, two renames of the same name can
        // then never race and publish divergent content
        if (names_writing.count(job.name) > 0) {
            stats.n_writes_dropped++;
            return false;
        }

        // the writing batch counts against the budget too, a job that does not fit beside it
        // is dropped and the caller keeps the state
        if (writing_size + job.size_file > ram_budget) {
            stats.n_writes_dropped++;
            return false;
        }

        for (auto it = jobs_pending.begin(); it != jobs_pending.end();) {
            if (it->name == job.name) {
                // the claim is collected before the counter moves: a push that throws then leaves
                // the job queued and its bytes counted, which agrees, instead of the reverse
                if (budget) {
                    claims_out.push(it->budget_claim);
                }
                jobs_pending_size -= it->size_file;
                it = jobs_pending.erase(it);
            } else {
                ++it;
            }
        }

        // the queue is bounded with the writing batch, the oldest jobs are dropped to make
        // room: they are re-derivable
        while (!jobs_pending.empty() && jobs_pending_size + writing_size + job.size_file > ram_budget) {
            SRV_TRC(" - write queue is full, dropping the oldest job '%s'\n", jobs_pending.front().name.c_str());
            // the claim is collected before the counter moves, same reason as above
            if (budget) {
                claims_out.push(jobs_pending.front().budget_claim);
            }
            jobs_pending_size -= jobs_pending.front().size_file;
            // a deferred job can sit here with its name in names_writing, free the identity with it
            names_writing.erase(jobs_pending.front().name);
            jobs_pending.pop_front();
            stats.n_writes_dropped++;
        }

        job.budget_claim = budget_claim;
        job.t_queued     = ggml_time_us();

        // the gate the writer compares against: the activity that preceded this job, read before
        // this save() stamps t_last_activity below
        job.t_gate = t_last_activity;

        jobs_pending_size += job.size_file;
        jobs_pending.push_back(std::move(job));
        t_last_activity = ggml_time_us();
        cv.notify_all();

        claim_release.owned = false; // the queued job owns the claim now
    }

    if (server_kv_trace()) {
        SRV_DBG("__KV_TRACE__ save queued '%s' us=%lld\n", job_name.c_str(), (long long) (ggml_time_us() - t_save0));
    }

    return true;
}

bool server_prompt_cache_disk::save(server_prompt_cache_state && state) {
    return save(state);
}

server_prompt_cache_disk::entry_list::iterator server_prompt_cache_disk::find(const server_tokens & tokens, size_t n_prefix_min, size_t n_tokens_max) {
    auto it_best = entries.end();

    // a disk read must gain more than min_tokens over the best the RAM cache has
    size_t n_prefix_best = n_prefix_min + params.min_tokens;

    for (auto it = entries.begin(); it != entries.end(); ++it) {
        const size_t n_cur = it->tokens.size();
        if (n_cur == 0 || n_cur > n_tokens_max) {
            continue;
        }

        // a file a read could not validate is not offered: the read path unlinks nothing, so
        // without this the same broken file would be selected and fail again
        if (it->suspect) {
            continue;
        }

        const size_t n_prefix_cur = tokens.get_common_prefix(it->tokens);

        // don't trash large prompts
        if (n_prefix_cur < 0.25f * n_cur) {
            continue;
        }

        // a longer entry wins an equal prefix: a crash between a publication and the prefix
        // removal leaves both indexed, the longer one is the newer commit
        const bool better = n_prefix_cur > n_prefix_best ||
                (n_prefix_cur == n_prefix_best && it_best != entries.end() && n_cur > it_best->tokens.size());

        if (better) {
            n_prefix_best = n_prefix_cur;
            it_best       = it;
        }
    }

    return it_best;
}

bool server_prompt_cache_disk::has_better(const server_tokens & tokens, size_t n_prefix_min, size_t n_tokens_max) {
    {
        std::lock_guard<std::mutex> lk(mutex);
        if (find(tokens, n_prefix_min, n_tokens_max) != entries.end()) {
            return true;
        }
    }

    // a write-idle replica must see the files the other replicas committed
    refresh_if_dir_changed();

    std::lock_guard<std::mutex> lk(mutex);
    return find(tokens, n_prefix_min, n_tokens_max) != entries.end();
}

bool server_prompt_cache_disk::load(const server_tokens & tokens, size_t n_prefix_min, size_t n_tokens_max, server_prompt_cache_state & state) {
    // the read path takes no directory lock: it selects the name under the mutex, reads the file
    // outside it and revalidates by physical identity. Two passes at most, the second re-indexes when the
    // first read found the index behind the directory
    bool reindex = false;

    for (int attempt = 0; attempt < 2; attempt++) {
        if (reindex) {
            refresh();
            reindex = false;
        }

        std::string name;
        bool scan = false;
        {
            std::lock_guard<std::mutex> lk(mutex);
            const auto it = find(tokens, n_prefix_min, n_tokens_max);
            if (it == entries.end()) {
                if (attempt != 0) {
                    return false;
                }
                scan = true;
            } else {
                SRV_TRC(" - found better prompt on disk with length %zu\n", it->tokens.size());
                name = it->name;
            }
        }

        if (scan) {
            // a write-idle replica must see the files the other replicas committed
            refresh_if_dir_changed();

            std::lock_guard<std::mutex> lk(mutex);
            const auto it = find(tokens, n_prefix_min, n_tokens_max);
            if (it == entries.end()) {
                return false;
            }
            SRV_TRC(" - found better prompt on disk with length %zu\n", it->tokens.size());
            name = it->name;
        }

        const auto outcome = read(name, state);

        if (outcome == read_outcome::ok) {
            return true;
        }

        // an allocation failure and an operational failure are not worth a second pass, the file
        // itself is not the problem
        if (outcome == read_outcome::no_memory || outcome == read_outcome::io_error) {
            return false;
        }

        // gone and stale mean the index is behind the directory, the second pass re-indexes.
        // broken means the entry is suspect now: find() skips it, so the second pass can only
        // reach a different match
        reindex = outcome == read_outcome::gone || outcome == read_outcome::stale;
    }

    return false;
}

server_prompt_cache_disk::read_outcome server_prompt_cache_disk::read(const std::string & name, server_prompt_cache_state & state) {
    server_prompt_cache_state res;

    const int64_t t_start = ggml_time_us();

    // the claim and the identity the index holds for the file are taken under one short lock:
    // nothing else may erase the entry or change its size between the two. The bulk read then runs
    // with the mutex released, no iterator crosses that boundary
    size_t   size_indexed = 0;
    size_t   n_tokens     = 0;
    server_cache_disk_file_identity identity_indexed;

    {
        std::lock_guard<std::mutex> lk(mutex);

        const auto it = std::find_if(entries.begin(), entries.end(), [&name](const auto & e) { return e.name == name; });
        if (it == entries.end()) {
            // erased or replaced between the selection in load() and the claim here
            return read_outcome::gone;
        }

        size_indexed   = it->size;
        n_tokens       = it->tokens.size();
        identity_indexed = it->identity;

        in_use[name]++;
    }

    // the name is referenced, not copied: a copy that threw here would leave the claim above
    // held for the life of the process, and the janitor would never evict that file
    struct in_use_guard {
        server_prompt_cache_disk * self;
        const std::string & name;
        ~in_use_guard() {
            std::lock_guard<std::mutex> lk(self->mutex);
            const auto it = self->in_use.find(name);
            if (it != self->in_use.end() && --(it->second) <= 0) {
                self->in_use.erase(it);
            }
        }
    } in_use_guard { this, name };

    auto outcome = read_outcome::broken;
    bool     is_crc = false;
    std::string reason;

    try {
        file_ptr in(open_file(dir / name));
        if (!in) {
            // only a missing file is gone, an open that failed for another reason is operational
            if (errno != ENOENT) {
                throw_read_error(errno, "the file could not be opened");
            }

            SRV_TRC(" - '%s' is gone\n", name.c_str());
            return read_outcome::gone;
        }

        server_cache_disk_file_identity identity_actual;

        // not an errno lookup: the identity call does not set one on every platform, and neither
        // classification would mark the file, so the operational error is stated as it is
        if (!file_identity_from_handle(in.get(), identity_actual)) {
            throw server_cache_disk_io_error("the file identity is unavailable");
        }
        if (!same_file_identity(identity_actual, identity_indexed)) {
            throw server_cache_disk_stale_error("the file was replaced");
        }

        server_prompt_cache_disk_entry cur;
        cur.name     = name;
        cur.size     = identity_actual.size;
        cur.identity = identity_actual;
        const auto header = read_header(in.get(), compat, params.has_mtmd, cur);

        res.prompt.tokens = std::move(cur.tokens);

        res.data.main = std::make_shared<common_state_data>();
        res.data.drft = std::make_shared<common_state_data>();
        res.data.main->resize(header.size_main);
        res.data.drft->resize(header.size_drft);

        uint32_t crc_main = 0, crc_drft = 0;
        read_bytes_crc(in.get(), res.data.main->data(), header.size_main, crc_main);
        read_bytes_crc(in.get(), res.data.drft->data(), header.size_drft, crc_drft);

        if (crc_main != header.crc_main) {
            throw server_cache_disk_crc_error("crc mismatch in state");
        }
        if (crc_drft != header.crc_drft) {
            throw server_cache_disk_crc_error("crc mismatch in draft state");
        }

        uint64_t size_checkpoints = 0;
        uint32_t crc_checkpoints  = 0;

        for (uint64_t i = 0; i < header.n_checkpoints; i++) {
            server_cache_disk_checkpoint ckpt_header;
            read_bytes(in.get(), &ckpt_header, sizeof(ckpt_header));
            crc_checkpoints = crc32_update(crc_checkpoints, &ckpt_header, sizeof(ckpt_header));

            size_checkpoints += sizeof(ckpt_header) + ckpt_header.size_tgt + ckpt_header.size_dft + ckpt_header.size_spec;
            if (size_checkpoints > header.size_checkpoints) {
                // the checkpoints of the file add up past the section its own header describes
                throw server_cache_disk_malformed_error("invalid checkpoint size");
            }

            auto ckpt = std::make_shared<common_prompt_checkpoint>();
            ckpt->n_tokens = ckpt_header.n_tokens;
            ckpt->pos_min  = ckpt_header.pos_min;
            ckpt->pos_max  = ckpt_header.pos_max;
            ckpt->data_tgt.resize(ckpt_header.size_tgt);
            ckpt->data_dft.resize(ckpt_header.size_dft);
            ckpt->data_spec.resize(ckpt_header.size_spec);

            const auto read_crc = [&in, &crc_checkpoints](void * data, size_t size) {
                read_bytes(in.get(), data, size);
                crc_checkpoints = crc32_update(crc_checkpoints, data, size);
            };

            read_crc(ckpt->data_tgt.data(), ckpt_header.size_tgt);
            read_crc(ckpt->data_dft.data(), ckpt_header.size_dft);
            read_crc(ckpt->data_spec.data(), ckpt_header.size_spec);

            res.prompt.checkpoints.push_back(std::move(ckpt));
        }

        if (size_checkpoints != header.size_checkpoints || crc_checkpoints != header.crc_checkpoints) {
            throw server_cache_disk_crc_error("crc mismatch in checkpoints");
        }

        // the only path that produces ok: the file was read whole and every crc matched
        outcome = read_outcome::ok;
    } catch (const server_cache_disk_stale_error & e) {
        // the index holds an old instance, the file itself can be a valid newer commit: another
        // process replaced it while this replica was reading. Nothing is wrong with the file
        outcome = read_outcome::stale;
        reason  = e.what();
    } catch (const server_cache_disk_crc_error & e) {
        outcome = read_outcome::broken;
        is_crc  = true;
        reason  = e.what();
    } catch (const server_cache_disk_malformed_error & e) {
        outcome = read_outcome::broken;
        reason  = e.what();
    } catch (const server_cache_disk_truncated_error & e) {
        outcome = read_outcome::broken;
        reason  = e.what();
    } catch (const server_cache_disk_io_error & e) {
        // the read failed outside the file, the file is not proven bad by it
        outcome = read_outcome::io_error;
        reason  = e.what();
    } catch (const server_cache_disk_permission_error & e) {
        outcome = read_outcome::io_error;
        reason  = e.what();
    } catch (const std::bad_alloc & e) {
        SRV_ERR("failed to allocate memory for '%s': %s\n", name.c_str(), e.what());
        return read_outcome::no_memory;
    } catch (const std::exception & e) {
        // a failure that cannot be classified is not a verdict on the file either: quarantining
        // on it would let an operational hiccup destroy a healthy snapshot
        outcome = read_outcome::io_error;
        reason  = e.what();
    }

    // the read path holds no directory lock, so it cannot unlink: a file another process is
    // replacing could be removed here under a live writer. A file a read proved unusable is marked
    // suspect instead, find() stops offering it and a writer reclaims the file at its next janitor
    // pass. A stale or operational failure leaves the entry as it is, the file it met can be good
    // a successful read skips this and falls through to the success path below
    if (outcome != read_outcome::ok) {
        std::lock_guard<std::mutex> lk(mutex);

        if (outcome == read_outcome::stale) {
            SRV_TRC("'%s': %s\n", name.c_str(), reason.c_str());
        } else if (outcome == read_outcome::io_error) {
            SRV_WRN("'%s': the read failed, %s, the file is left as it is\n", name.c_str(), reason.c_str());
        } else {
            SRV_WRN("'%s': %s\n", name.c_str(), reason.c_str());

            if (is_crc) {
                stats.n_crc_errors++;
            }

            mark_suspect(name, identity_indexed);
        }

        return outcome;
    }

    SRV_INF("loaded prompt with %zu tokens from disk, %.3f MiB, '%s'\n", n_tokens, size_indexed / (1024.0 * 1024.0), name.c_str());

    {
        std::lock_guard<std::mutex> lk(mutex);

        stats.n_loads++;
        stats.size_loaded += size_indexed;
        stats.t_load      += ggml_time_us() - t_start;

        const auto it = std::find_if(entries.begin(), entries.end(), [&](const auto & e) {
            return e.name == name && same_file_identity(e.identity, identity_indexed);
        });
        if (it != entries.end()) {
            it->suspect   = false;
            it->validated = true;
        }
    }
    touch(name, identity_indexed);

    state = std::move(res);

    return read_outcome::ok;
}

void server_prompt_cache_disk::reclaim_suspects() {
    if (!suspects_pending.load() || stopping.load()) {
        return;
    }

    const int64_t t_now   = ggml_time_us();
    const int64_t t_retry = t_suspect_retry.load();

    if (t_retry != 0 && t_now < t_retry) {
        return;
    }

    // janitor(false) runs the ttl and the suspect passes only, no eviction: this is the
    // reclamation of quarantined files, not making room. It runs on a writer thread, the
    // inference thread is never made to wait for it
    janitor(false);

    // the gate is cleared under the same mutex every marker takes, so a mark that lands while
    // this pass runs is seen by it and one that lands after it re-opens the gate. Clearing it
    // outside the lock would let the two interleave and drop a suspect on the floor
    bool still = false;
    {
        std::lock_guard<std::mutex> lk(mutex);
        still = std::any_of(entries.begin(), entries.end(), [](const auto & e) { return e.suspect; });

        if (!still) {
            t_suspect_retry.store(0);
            suspects_pending.store(false);
        }
    }

    // a suspect is still there, the next delay tries once more rather than scanning every wake
    if (still) {
        t_suspect_retry.store(t_now + SUSPECT_SWEEP_RETRY_US);
    }
}

// reclaims the tmp files no writer can be using any more. An old mtime proves nothing on its own,
// a slow writer is still writing, so the proof is the pid of the writer being gone or, for this
// process, an id that is no longer in flight. It runs on a writer thread under the directory lock,
// the read path never removes a tmp
void server_prompt_cache_disk::sweep_orphan_tmps() {
    if (stopping.load()) {
        return;
    }

    const int64_t t_now   = ggml_time_us();
    const int64_t t_next  = t_tmp_sweep.load();

    if (t_next != 0 && t_now < t_next) {
        return;
    }

    // the deadline is set before the scan: a sweep that finds nothing must not run again on the
    // next wake, and one that fails keeps the deadline instead of retrying at once
    t_tmp_sweep.store(t_now + TMP_SWEEP_INTERVAL_US);

    // one attempt only, a lock another replica holds means the next sweep tries again
    dir_lock_scope dir_lock(lock, [] { return false; });

    if (!dir_lock.acquired()) {
        return;
    }

    std::error_code ec;
    fs::directory_iterator it(dir, ec);

    // an incomplete scan proves nothing about the tmps, the next sweep tries again
    if (ec) {
        SRV_WRN("failed to scan '%s' for orphan tmp files: %s\n", dir.string().c_str(), ec.message().c_str());

        return;
    }

    std::vector<fs::path> orphans;

    for (const auto & file : it) {
        if (!file.is_regular_file(ec)) {
            continue;
        }

        const std::string name = file.path().filename().string();

        tmp_name_parts parts;

        // a name that is not the tmp format of this cache is not ours to remove
        if (!parse_tmp_name(name, parts)) {
            continue;
        }

        if (parts.pid == current_pid()) {
            // an id in the set is a tmp a writer of this process is still holding
            if (tmp_inflight_has(parts.id)) {
                continue;
            }
        } else if (pid_alive(parts.pid)) {
            continue;
        }

        orphans.push_back(file.path());
    }

    for (const auto & path : orphans) {
        if (fs::remove(path, ec)) {
            SRV_TRC(" - reclaiming the tmp file '%s' of a writer that is gone\n", path.string().c_str());
        } else if (ec) {
            SRV_WRN("failed to reclaim the tmp file '%s': %s\n", path.string().c_str(), ec.message().c_str());
        }
    }
}

void server_prompt_cache_disk::janitor(bool evict) {
    std::error_code ec;

    struct victim {
        std::string name;
        server_cache_disk_file_identity identity;
    };

    // the in-memory index stands in for a directory scan, it is refreshed at the start of each batch
    std::vector<victim> victims_evict;
    std::vector<victim> victims_ttl;

    // a file a read could not validate: the read path holds no directory lock so it only marks it,
    // this pass reclaims it. Collected in both passes, or the early return below would skip a pass
    // that has nothing else to do and the file would stay until the next eviction
    std::vector<victim> victims_suspect;

    {
        std::lock_guard<std::mutex> lk(mutex);

        // pending and in-flight writes hold disk too: their tmp files are on disk before the
        // commit, they must count against the limit or the budget is overshot
        size_t occupied = jobs_pending_size + writing_size;
        for (const auto & entry : entries) {
            // charged in writing_size already, counting it twice would over-count
            if (names_writing.count(entry.name) > 0) {
                continue;
            }
            occupied += entry.size;
        }

        // the entries are oldest first, the in-use files are skipped
        if (evict && limit_size > 0 && occupied > limit_size) {
            for (const auto & entry : entries) {
                if (occupied <= limit_size) {
                    break;
                }

                if (in_use.count(entry.name) == 0) {
                    victims_evict.push_back({ entry.name, entry.identity });
                    occupied -= entry.size;
                }
            }
        }

        if (params.ttl_seconds > 0) {
            const auto t_thold = fs::file_time_type::clock::now() - std::chrono::seconds(params.ttl_seconds);

            for (const auto & entry : entries) {
                if (entry.t_used < t_thold && in_use.count(entry.name) == 0) {
                    victims_ttl.push_back({ entry.name, entry.identity });
                }
            }
        }

        for (const auto & entry : entries) {
            if (entry.suspect && in_use.count(entry.name) == 0) {
                victims_suspect.push_back({ entry.name, entry.identity });
            }
        }
    }

    if (victims_evict.empty() && victims_ttl.empty() && victims_suspect.empty()) {
        return;
    }

    // the guard closes the lock when this function returns, whatever the path out of it is
    dir_lock_scope dir_lock(lock, [&] { return !stopping; });

    if (!dir_lock.acquired()) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            SRV_WRN("%s", "failed to lock the disk prompt cache directory, do not share it with another server\n");
        }
        return;
    }

    // a consistent cross-process view: the directory is read again under the lock and the
    // fresh tmp files of other processes count too, the victims are recomputed against it,
    // a stale snapshot cannot evict the wrong files or miss the occupancy
    refresh();

    size_t occupied = 0;
    {
        std::lock_guard<std::mutex> lk(mutex);
        victims_evict.clear();
        victims_ttl.clear();
        victims_suspect.clear();

        occupied = jobs_pending_size + writing_size;
        for (const auto & entry : entries) {
            // charged in writing_size already, counting it twice would over-count
            if (names_writing.count(entry.name) == 0) {
                occupied += entry.size;
            }
        }
    }

    for (const auto & file : fs::directory_iterator(dir, ec)) {
        if (!file.is_regular_file(ec)) {
            continue;
        }
        const std::string name = file.path().filename().string();

        tmp_name_parts parts;
        if (!parse_tmp_name(name, parts)) {
            continue;
        }

        // this process's own tmp files are already counted via writing_size, a second count would
        // over-count. The sweep is what reclaims the ones no writer holds
        if (parts.pid == current_pid()) {
            continue;
        }
        const auto t_used = file.last_write_time(ec);
        if (fs::file_time_type::clock::now() - t_used <= std::chrono::microseconds(TMP_MAX_AGE_US)) {
            occupied += file.file_size(ec);
        }
    }

    {
        std::lock_guard<std::mutex> lk(mutex);
        if (evict && limit_size > 0) {
            for (const auto & entry : entries) {
                if (occupied <= limit_size) {
                    break;
                }

                if (in_use.count(entry.name) == 0) {
                    victims_evict.push_back({ entry.name, entry.identity });
                    occupied -= entry.size;

                    SRV_TRC(" - making room on disk, removing '%s' (size = %.3f MiB)\n", entry.name.c_str(), entry.size / (1024.0 * 1024.0));
                }
            }
        }

        if (params.ttl_seconds > 0) {
            const auto t_thold = fs::file_time_type::clock::now() - std::chrono::seconds(params.ttl_seconds);

            for (const auto & entry : entries) {
                if (entry.t_used < t_thold && in_use.count(entry.name) == 0) {
                    victims_ttl.push_back({ entry.name, entry.identity });
                }
            }
        }

        for (const auto & entry : entries) {
            if (entry.suspect && in_use.count(entry.name) == 0) {
                victims_suspect.push_back({ entry.name, entry.identity });
            }
        }
    }

    size_t n_kept   = 0; // the indexed file is not there, replaced or gone, not ours to remove
    size_t n_failed = 0;

    for (const auto & v : victims_evict) {
        switch (remove(v.name, v.identity)) {
            case remove_result::removed: {
                std::lock_guard<std::mutex> lk(mutex);
                stats.n_evictions++;
                break;
            }
            case remove_result::absent:       break;
            case remove_result::already_gone: break;
            case remove_result::kept:         n_kept++;   break;
            case remove_result::failed:       n_failed++; break;
        }
    }

    for (const auto & v : victims_ttl) {
        switch (remove(v.name, v.identity)) {
            case remove_result::removed:      break;
            case remove_result::already_gone: break;
            case remove_result::absent:       break;
            case remove_result::kept:         n_kept++;   break;
            case remove_result::failed:       n_failed++; break;
        }
    }

    for (const auto & v : victims_suspect) {
        SRV_TRC(" - reclaiming '%s' (size = %.3f MiB)\n", v.name.c_str(), v.identity.size / (1024.0 * 1024.0));

        switch (remove(v.name, v.identity)) {
            case remove_result::removed:      break;
            case remove_result::already_gone: break;
            case remove_result::absent:       break;
            case remove_result::kept:         n_kept++;   break;
            case remove_result::failed:       n_failed++; break;
        }
    }

    // one line per pass, a read-only directory would otherwise log every victim
    if (n_failed > 0) {
        SRV_WRN("the janitor could not remove %zu of %zu files\n", n_failed,
                victims_evict.size() + victims_ttl.size() + victims_suspect.size());
    }
}

bool server_prompt_cache_disk::check_min_free(const fs::path & dir, size_t min_free_mib) {
#ifndef _WIN32
    struct statvfs s;

    if (statvfs(dir.string().c_str(), &s) == 0) {
        const uint64_t avail = (uint64_t) s.f_bavail * (uint64_t) s.f_frsize;
        return avail >= 1024ull*1024ull*min_free_mib;
    }
#endif

    return true;
}

server_prompt_cache_disk::write_outcome server_prompt_cache_disk::write_job_to_disk(write_job & job) {
    const int64_t t_start = ggml_time_us();

    const fs::path path = dir / job.name;

    // the tmp name is built when the file is created, below. The id comes from a process wide
    // counter, a per-object one would give two cache objects of one process the same name
    fs::path path_tmp;
    uint64_t tmp_id = g_next_tmp_id.fetch_add(1);

    // drft may be null, save() computes the header size null-tolerantly
    static const common_state_data empty_drft;
    const common_state_data & drft = job.drft ? *job.drft : empty_drft;

    // the CRCs are computed here, off the caller's path
    const int64_t t_crc0 = server_kv_trace() ? ggml_time_us() : 0;
    job.header.crc_main = crc32_update(0, job.main->data(), job.main->size());
    job.header.crc_drft = crc32_update(0, drft.data(), drft.size());

    uint32_t crc_checkpoints = 0;

    for (const auto & ckpt : job.checkpoints) {
        const server_cache_disk_checkpoint ckpt_header = make_ckpt_header(*ckpt);

        crc_checkpoints = crc32_update(crc_checkpoints, &ckpt_header, sizeof(ckpt_header));
        crc_checkpoints = crc32_update(crc_checkpoints, ckpt->data_tgt.data(), ckpt_header.size_tgt);
        crc_checkpoints = crc32_update(crc_checkpoints, ckpt->data_dft.data(), ckpt_header.size_dft);
        crc_checkpoints = crc32_update(crc_checkpoints, ckpt->data_spec.data(), ckpt_header.size_spec);
    }

    job.header.crc_checkpoints = crc_checkpoints;

    if (server_kv_trace()) {
        SRV_DBG("__KV_TRACE__ crc us=%lld\n", (long long) (ggml_time_us() - t_crc0));
    }

    // validation and fingerprints belong to one physical instance. The directory lock keeps a
    // cooperating writer from replacing that instance between the identity check and the skip
    bool dedup_candidate = false;
    server_cache_disk_file_identity dedup_identity;
    {
        std::lock_guard<std::mutex> lk(mutex);
        for (const auto & e : entries) {
            if (e.name == job.name && !e.suspect && e.validated && e.fp_valid && e.size == job.size_file
                    && e.fp_tokens      == job.header.crc_tokens
                    && e.fp_main        == job.header.crc_main
                    && e.fp_drft        == job.header.crc_drft
                    && e.fp_checkpoints == job.header.crc_checkpoints) {
                dedup_candidate = true;
                dedup_identity  = e.identity;
                break;
            }
        }
    }

    bool dedup = false;
    if (dedup_candidate) {
        dir_lock_scope dir_lock(lock, [&] { return !stopping; });
        server_cache_disk_file_identity actual;
        if (dir_lock.acquired() && file_identity_from_path(path, actual)
                && same_file_identity(actual, dedup_identity)) {
            std::lock_guard<std::mutex> lk(mutex);
            const auto it = std::find_if(entries.begin(), entries.end(), [&](const auto & e) {
                return e.name == job.name && !e.suspect && e.validated && same_file_identity(e.identity, dedup_identity);
            });
            if (it != entries.end()) {
                stats.n_writes_dedup++;
                dedup = true;
            }
        }
    }

    if (dedup) {
        // TTL and LRU eviction must not starve when every write dedup-skips
        janitor();
        return write_outcome::done;
    }

    // crash-safety ordering: the data is fsynced before the atomic rename makes it visible
    const int64_t t_io0 = server_kv_trace() ? ggml_time_us() : 0;
    std::error_code ec;
    FILE * f      = nullptr;
    int open_err  = 0;

    // the id is in the in-flight set before the file is created, so a sweep that sees the tmp finds
    // it there and keeps it. The guard releases it when this write is over
    tmp_id_guard tmp_inflight;

    // O_EXCL: a name already on disk belongs to another writer, it is never truncated or reused
    for (int attempt = 0; f == nullptr && attempt < TMP_OPEN_ATTEMPTS; ++attempt) {
        path_tmp = dir / (job.name + "." + std::to_string(current_pid()) + "." + std::to_string(tmp_id) + ".tmp");

        tmp_inflight.acquire(tmp_id);

        const int fd = open_file_excl(path_tmp);

        open_err = errno;

        if (fd < 0) {
            tmp_inflight.release();

            if (open_err != EEXIST) {
                break; // an operational failure, another name cannot help
            }

            tmp_id = g_next_tmp_id.fetch_add(1);

            continue;
        }

        f = fdopen(fd, "wb");

        if (f == nullptr) {
            open_err = errno;

            close_fd(fd);
            tmp_inflight.release();
            fs::remove(path_tmp, ec); // the empty file is this attempt's, no writer holds the name

            break;
        }
    }

    if (f == nullptr) {
        SRV_ERR("failed to open '%s': %s\n", path_tmp.string().c_str(), std::strerror(open_err));

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return write_outcome::retry;
    }

    // the inode this attempt created: the cleanup and the check below only act on a name that
    // still holds it, a tmp file replaced in the meantime is another writer's work
    server_cache_disk_file_identity tmp_identity;
    const bool tmp_identity_known = file_identity_from_handle(f, tmp_identity);

    // no short circuit on any of the writes: every chunk is attempted and counted, so one
    // failure is not hidden behind another and the total below is the whole truth
    size_t n_written = 0;
    bool   ok        = write_chunk(f, &job.header, sizeof(job.header), n_written);

    ok = write_chunk(f, job.tokens_data.data(), job.tokens_data.size(), n_written) && ok;
    ok = write_chunk(f, job.main->data(),       job.main->size(),       n_written) && ok;
    ok = write_chunk(f, drft.data(),            drft.size(),            n_written) && ok;

    for (const auto & ckpt : job.checkpoints) {
        const server_cache_disk_checkpoint ckpt_header = make_ckpt_header(*ckpt);

        ok = write_chunk(f, &ckpt_header, sizeof(ckpt_header),   n_written) && ok;
        ok = write_chunk(f, ckpt->data_tgt.data(), ckpt_header.size_tgt,  n_written) && ok;
        ok = write_chunk(f, ckpt->data_dft.data(), ckpt_header.size_dft,  n_written) && ok;
        ok = write_chunk(f, ckpt->data_spec.data(), ckpt_header.size_spec, n_written) && ok;
    }

    // the flush, the sync and the close are checked too: a buffered tail the flush dropped and a
    // close that reports an error both leave the file short of what was handed to the stream
    const bool clean   = ok && ferror(f) == 0;
    const bool flushed = fflush(f) == 0;
    const bool synced  = file_fsync(f);
    const bool closed  = fclose(f) == 0;
    f = nullptr;

    const bool write_ok = clean && flushed && synced && closed;

    if (server_kv_trace()) {
        SRV_DBG("__KV_TRACE__ write+fsync '%s' us=%lld ok=%d\n", job.name.c_str(),
                (long long) (ggml_time_us() - t_io0), (int) write_ok);
    }

    // the file on disk is validated against the length that was intended, before it can be
    // published: fwrite can report a full count while the flush drops the tail, and a size limit
    // or a full filesystem truncates the write without any of the calls above failing
    server_cache_disk_file_identity tmp_actual;
    const bool tmp_checked = file_identity_from_path(path_tmp, tmp_actual);

    if (!write_ok || !tmp_checked || tmp_actual.size != job.size_file ||
            (tmp_identity_known && !same_file_instance(tmp_actual, tmp_identity))) {
        SRV_ERR("failed to write '%s': %zu of %zu bytes, clean = %d, fflush = %d, fsync = %d, fclose = %d\n",
                path_tmp.string().c_str(), n_written, job.size_file, (int) clean, (int) flushed,
                (int) synced, (int) closed);

        remove_tmp_owned(path_tmp, tmp_identity, tmp_identity_known);

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return write_outcome::retry;
    }

    // the index entry and the prefix dedup need the tokens, deserialize them once here
    server_tokens job_tokens;
    try {
        llama_tokens packed(job.tokens_data.size() / sizeof(llama_token));
        memcpy(packed.data(), job.tokens_data.data(), job.tokens_data.size());
        job_tokens = server_tokens::deserialize(packed, params.has_mtmd);
    } catch (const std::exception & e) {
        SRV_WRN("failed to deserialize the tokens of '%s': %s\n", job.name.c_str(), e.what());
        remove_tmp_owned(path_tmp, tmp_identity, tmp_identity_known);

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return write_outcome::drop; // a retry cannot fix the job data
    }

    // the eviction waits for the rename, a failed write must not remove healthy entries
    janitor(false);

    if (params.min_free_mib > 0 && !check_min_free(dir, params.min_free_mib)) {
        SRV_WRN(" - not enough free disk space for '%s', skipping\n", job.name.c_str());
        remove_tmp_owned(path_tmp, tmp_identity, tmp_identity_known);

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return write_outcome::retry;
    }

    // the directory lock is held only for the prefix dedup and the rename
    const int64_t t_lock0 = server_kv_trace() ? ggml_time_us() : 0;

    // the guard closes the lock on every path out of this function. release() below hands it over
    // at the two points where it must be free, the janitor takes the same lock
    dir_lock_scope dir_lock(lock, [&] { return !stopping; });

    if (!dir_lock.acquired()) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            SRV_WRN("%s", "failed to lock the disk prompt cache directory, do not share it with another server\n");
        }
        remove_tmp_owned(path_tmp, tmp_identity, tmp_identity_known);

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return write_outcome::retry;
    }

    // the victims are collected by name under the mutex, no iterator leaves this block: the
    // prefix scan is cheap, the removals below run with the mutex reacquired
    std::vector<std::pair<std::string, server_cache_disk_file_identity>> prefix_victims;

    {
        std::lock_guard<std::mutex> lk(mutex);

        // the saved prompt replaces the prompts that are its strict prefixes
        for (const auto & e : entries) {
            const size_t n_cur = e.tokens.size();
            if (0 < n_cur && n_cur < job_tokens.size() && job_tokens.get_common_prefix(e.tokens) == n_cur) {
                SRV_TRC(" - removing obsolete prompt with length %zu from disk, '%s'\n", n_cur, e.name.c_str());
                prefix_victims.emplace_back(e.name, e.identity);
            }
        }
    }

    // the commit comes first: the state is visible before anything is removed, a rename that
    // fails must not have dropped the prefix files. The cache mutex is free across it
    fs::rename(path_tmp, path, ec);

    if (server_kv_trace()) {
        SRV_DBG("__KV_TRACE__ dir lock us=%lld\n", (long long) (ggml_time_us() - t_lock0));
    }

    if (ec) {
        // the lock is released before the failure is reported, no caller has to wait for it
        dir_lock.release();

        SRV_ERR("failed to rename '%s': %s\n", path_tmp.string().c_str(), ec.message().c_str());
        remove_tmp_owned(path_tmp, tmp_identity, tmp_identity_known);

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return write_outcome::retry;
    }

    // the directory lock is still held, so the size check inside remove() cannot be beaten by a
    // cooperating writer: a victim replaced in the meantime is kept and only unindexed
    size_t n_failed = 0;
    for (const auto & v : prefix_victims) {
        if (remove(v.first, v.second) == remove_result::failed) {
            n_failed++;
        }
    }

    // one line per pass, as in the janitor: a read-only directory would otherwise log
    // every victim
    if (n_failed > 0) {
        SRV_WRN("could not remove %zu of %zu obsolete prompts of '%s'\n", n_failed,
                prefix_victims.size(), job.name.c_str());
    }

    // the rename and the removals above changed directory entries, they are synced while the lock
    // is still held, or the atomic rename proves nothing about durability. A failure here is NOT a
    // failed write: the file is published, only the durability of the entry is unproven, and
    // reporting it as a failure would be the lie in the other direction
    if (!dir_fsync(dir)) {
        const uint64_t n_sync_failed = ++n_dir_sync_failed;

        if (n_sync_failed == 1 || (n_sync_failed % 1000) == 0) {
            SRV_WRN("the directory fsync failed after the commit of '%s', the file is published but its rename is not durable (%llu so far)\n",
                    job.name.c_str(), (unsigned long long) n_sync_failed);
        }
    }

    // the identity of the committed file, for the index. It is looked up twice, by path and then
    // through the open handle: the lookup failing says nothing about the publication, which has
    // already happened. What is not observed is not invented, so the entry keeps no identity and
    // stays unvalidated rather than pointing the index at an instance nobody has seen
    server_cache_disk_file_identity committed_identity;
    bool committed_identity_valid = file_identity_from_path(path, committed_identity);

    if (!committed_identity_valid) {
        file_ptr in(open_file(path));

        if (in && file_identity_from_handle(in.get(), committed_identity)) {
            committed_identity_valid = true;
        }
    }

    if (!committed_identity_valid) {
        SRV_WRN("'%s' is committed but its identity could not be read, it is indexed unvalidated and is_committed() stays false for it\n",
                job.name.c_str());
    }

    const auto t_committed = fs::last_write_time(path, ec);

    // the janitor takes the same lock, it must be free by now
    dir_lock.release();

    // the state is committed, the eviction of the older entries is safe now
    janitor();

    std::lock_guard<std::mutex> lk(mutex);

    entries.remove_if([&job](const auto & e) { return e.name == job.name; });

    server_prompt_cache_disk_entry entry;
    entry.name      = job.name;
    entry.size      = job.size_file;
    entry.identity  = committed_identity;
    entry.t_used    = t_committed;
    entry.tokens    = std::move(job_tokens);
    entry.validated = committed_identity_valid;
    entry.fp_valid       = true;
    entry.fp_tokens      = job.header.crc_tokens;
    entry.fp_main        = job.header.crc_main;
    entry.fp_drft        = job.header.crc_drft;
    entry.fp_checkpoints = job.header.crc_checkpoints;

    entries.push_back(std::move(entry));

    stats.n_saves++;
    stats.size_saved += job.size_file;
    stats.t_save     += ggml_time_us() - t_start;
    t_last_activity   = ggml_time_us();

    SRV_INF("saved prompt with %zu tokens to disk, %.3f MiB, '%s'\n", job.header.n_tokens, job.size_file / (1024.0 * 1024.0), job.name.c_str());

    return write_outcome::done;
}

void server_prompt_cache_disk::writer_loop() {
    std::list<write_job> jobs;

    for (;;) {
        // a suspect file a read quarantined has no other reclamation trigger on a replica that
        // never queues a write. One atomic read per wake when there is nothing to reclaim
        reclaim_suspects();

        // the tmp files a writer that died mid-write left behind have no other trigger either.
        // Throttled, so an idle process costs one atomic read per wake and one scan per interval
        sweep_orphan_tmps();

        size_t batch_size = 0;
        std::function<void()> handoff;
        size_t n_dropped = 0;

        {
            std::unique_lock<std::mutex> lk(mutex);
            // a queued handoff is the only work this writer can act on before the deadline: its
            // claim already defers the dispatch, so it waits for nothing. A queued job is not,
            // the idle gate holds it and a saturated permit pool defers it, waking on either
            // would spin the loop. The 1 s deadline is what re-checks both
            cv.wait_for(lk, std::chrono::seconds(1), [this] {
                return stopping.load() || (!handoff_cancel && !handoff_busy && !handoffs.empty());
            });

            // M7: the queued handoffs run one at a time, they gate the serving dispatch
            if (handoff_cancel) {
                // sleep/exit: the sync save loop covers the queued handoffs
                n_dropped = handoffs.size();
                if (n_dropped > 0) {
                    n_handoffs_in_flight.fetch_sub((int) n_dropped);
                    handoffs.clear();
                    // the dispatch deferred tasks for these claims, the retry below releases them
                    n_handoff_callbacks_in_flight++;
                    cv.notify_all();
                }
            } else if (!handoff_busy && !handoffs.empty()) {
                handoff = std::move(handoffs.front());
                handoffs.pop_front();
                handoff_busy = true;
            }
        }

        if (handoff) {
            run_handoff(std::move(handoff));
            continue;
        }

        // a dropped handoff never ran, but it gated the dispatch: without the retry the tasks
        // deferred for its claim wait for an event that never comes
        if (n_dropped > 0) {
            SRV_DBG("dropped %zu queued handoffs, stopping = %d, in_flight = %d, callbacks = %d\n",
                    n_dropped, stopping.load(), n_handoffs_in_flight.load(), n_handoff_callbacks_in_flight.load());

            n_dropped = 0;

            if (handoff_done) {
                handoff_done();
            }

            std::lock_guard<std::mutex> lk(mutex);
            n_handoff_callbacks_in_flight--;
            cv.notify_all();
        }

        {
            std::unique_lock<std::mutex> lk(mutex);

            // sleep/exit: the drain writes the queued jobs, the writers stay out of the way
            if (handoff_cancel && !stopping) {
                continue;
            }

            const bool last = stopping;

            if (!last) {
                if (jobs_pending.empty()) {
                    continue;
                }

                // the batch is written idle_seconds after the last activity that preceded the
                // oldest job, sustained load must not starve the writer
                const int64_t t_gate = jobs_pending.front().t_gate != 0 ?
                        jobs_pending.front().t_gate : jobs_pending.front().t_queued;

                if (params.idle_seconds > 0 && ggml_time_us() - t_gate < int64_t(params.idle_seconds)*1000000) {
                    continue;
                }
            }

            // only a slice of the queue is taken: the jobs behind it stay pending and keep their
            // order, so the gate below still sees the oldest job of the queue
            size_t n_sliced   = 0;
            size_t slice_size = 0;

            auto jt_slice_end = jobs_pending.begin();
            while (jt_slice_end != jobs_pending.end() && n_sliced < WRITER_SLICE_MAX) {
                slice_size += jt_slice_end->size_file;
                n_sliced++;
                ++jt_slice_end;
            }

            jobs.splice(jobs.end(), jobs_pending, jobs_pending.begin(), jt_slice_end);

            for (const auto & j : jobs) {
                names_writing.insert(j.name);
            }

            // the slice left the queue, its tmp files occupy the disk while writing
            batch_size        = slice_size;
            jobs_pending_size -= slice_size;
            writing_size      += batch_size;
            n_writing++;

            if (server_kv_trace() && !jobs.empty()) {
                SRV_DBG("__KV_TRACE__ writer batch n=%zu wait_us=%lld\n", jobs.size(),
                        (long long) (ggml_time_us() - jobs.front().t_queued));
            }
        }

        refresh();

        std::vector<std::list<write_job>::iterator> retry_jobs; // transient failures, one retry

        auto it = jobs.begin();

        for (; it != jobs.end(); ++it) {
            // M7: the permit is per job and released before any wait (rev E 3.8), the
            // drain writes the staged jobs without one
            int slot = -1;
            write_outcome outcome = write_outcome::done;

            if (permits && !stopping) {
                if (!acquire_permit(slot, false)) {
                    break; // capacity unavailable: defer the rest, deferral is not loss (rev E 3.7)
                }

                outcome = write_job_to_disk(*it);
                permits->release(slot);
            } else {
                outcome = write_job_to_disk(*it);
            }

            // the staged bytes are on disk, the global claim is released with the write
            if (budget) {
                budget->release(it->budget_claim);
            }

            // a transient failure gets one retry, a final drop invalidates the sweep signature
            if (outcome == write_outcome::retry && it->n_attempts < 1) {
                it->n_attempts++;
                retry_jobs.push_back(it);
            } else if (outcome != write_outcome::done) {
                if (write_dropped) {
                    write_dropped(it->prompt_hash);
                }
            }
        }

        // the claims of the retried jobs are re-acquired before the lock: the budget takes a
        // blocking flock on its table, holding the cache mutex across it would stall every
        // reader and writer of this process
        claim_list retry_claims(budget.get());

        if (budget) {
            retry_claims.reserve(retry_jobs.size());

            for (const auto & jt : retry_jobs) {
                const size_t job_mib = (jt->size_file + (1024ull*1024ull) - 1) / (1024ull*1024ull);
                retry_claims.push(budget->try_acquire(job_mib));
            }
        }

        {
            std::lock_guard<std::mutex> lk(mutex);
            // it is the first unwritten job: the written ones leave names_writing, the
            // deferred rest goes back to the queue front
            for (auto jt = jobs.begin(); jt != it; ++jt) {
                names_writing.erase(jt->name);
            }
            // a retried job goes back to the queue with the claim re-acquired above, a denied one
            // is dropped
            for (size_t i = 0; i < retry_jobs.size(); i++) {
                auto jt = retry_jobs[i];
                const auto prompt_hash = jt->prompt_hash;
                bool dropped = false;

                if (budget) {
                    dropped = retry_claims.peek(i).seq == 0;
                }

                if (dropped) {
                    stats.n_writes_dropped++;
                    if (write_dropped) {
                        write_dropped(prompt_hash);
                    }
                    // the claim stays in the list, its destructor gives it back
                } else {
                    jobs_pending_size += jt->size_file;
                    jobs_pending.push_front(std::move(*jt));

                    // the claim changes hands only once the job is queued, and it is written into
                    // the queued job and not into the moved-from one jt still points at: a push
                    // that throws leaves the list the owner and its destructor gives the claim
                    // back, a job has no releasing destructor of its own. take() cannot throw, so
                    // there is no instant at which neither container owns the claim
                    if (budget) {
                        jobs_pending.front().budget_claim = retry_claims.take(i);
                    }
                }

                jobs.erase(jt);
            }
            if (it != jobs.end()) {
                size_t n_deferred = 0;
                for (auto jt = it; jt != jobs.end(); ++jt, n_deferred++) {
                    jobs_pending_size += jt->size_file;
                }
                jobs_pending.splice(jobs_pending.begin(), jobs, it, jobs.end());
                stats.n_writes_deferred += n_deferred;
            }
            n_writing--;
            writing_size -= batch_size;
            cv.notify_all();
        }

        jobs.clear();

        if (stopping && jobs_pending.empty()) {
            return;
        }
    }
}

bool server_prompt_cache_disk::queue_handoff(std::function<void()> fn) {
    std::lock_guard<std::mutex> lk(mutex);

    if (handoff_cancel || stopping) {
        return false;
    }

    handoffs.push_back(std::move(fn));
    n_handoffs_in_flight.fetch_add(1);
    cv.notify_all();

    return true;
}

void server_prompt_cache_disk::cancel_handoffs() {
    {
        std::lock_guard<std::mutex> lk(mutex);
        handoff_cancel = true;
    }

    // the running handoffs and their callbacks finish, the queued ones are dropped by the writers
    std::unique_lock<std::mutex> lk(mutex);
    SRV_DBG("waiting for handoffs, in_flight = %d, callbacks = %d, queued = %zu, stopping = %d\n",
            n_handoffs_in_flight.load(), n_handoff_callbacks_in_flight.load(), handoffs.size(), stopping.load());
    cv.wait(lk, [this] {
        return n_handoffs_in_flight.load() == 0 && n_handoff_callbacks_in_flight == 0;
    });

    // if this line never appears a handoff is stuck and the join will not return
    SRV_DBG("%s", "handoff wait complete\n");
}

void server_prompt_cache_disk::run_handoff(std::function<void()> fn) {
    int slot = -1;
    bool have = false;

    if (permits) {
        // the abort keeps a sleep/exit join bounded, the deferred handoff is covered by
        // the sync save loop (rev E 3.9)
        have = acquire_permit(slot, true);
    } else {
        have = true;
    }

    if (!have) {
        // a full pool waits, so a refusal here is a cancel, a shutdown or a ticket write fault
        SRV_DBG("handoff deferred, permit not acquired, cancel = %d, stopping = %d, in_flight = %d, callbacks = %d\n",
                handoff_cancel.load(), stopping.load(), n_handoffs_in_flight.load(), n_handoff_callbacks_in_flight.load());
    }

    if (have) {
        fn();
    }

    if (have && permits) {
        permits->release(slot);
    }

    // the extraction is over and the claim is released, but the callback is not: a join
    // returning here would free the model under the retry the callback triggers
    {
        std::lock_guard<std::mutex> lk(mutex);
        n_handoff_callbacks_in_flight++;
        n_handoffs_in_flight.fetch_sub(1);
        cv.notify_all();
    }

    // the claim gate may have deferred tasks while this handoff ran, retry them
    if (handoff_done) {
        handoff_done();
    }

    {
        std::lock_guard<std::mutex> lk(mutex);
        n_handoff_callbacks_in_flight--;
        // another writer may only start once the callback is out of the way
        handoff_busy = false;
        cv.notify_all();
    }
}

bool server_prompt_cache_disk::acquire_permit(int & slot_out, bool blocking) {
    if (!permits) {
        slot_out = -1;
        return true;
    }

    const int P = permits->n_slots();

    if (P <= 0) {
        slot_out = -1;
        return true; // coordination unavailable, do not block the caller
    }

    const uint32_t base = (uint32_t) permit_slot_rr.fetch_add(1);

    for (int i = 0; i < P; i++) {
        const int s = (int) ((base + (uint32_t) i) % (uint32_t) P);
        if (permits->try_acquire(s, &handoff_cancel)) {
            slot_out = s;
            return true;
        }
    }

    if (!blocking) {
        return false;
    }

    const uint32_t anchor = base % (uint32_t) P;
    if (permits->acquire((int) anchor, &handoff_cancel)) {
        slot_out = (int) anchor;
        return true;
    }

    return false;
}

void server_prompt_cache_disk::flush() {
    std::unique_lock<std::mutex> lk(mutex);
    cv.wait(lk, [this] { return jobs_pending.empty() && n_writing == 0; });
}

bool server_prompt_cache_disk::is_idle(int idle_seconds) const {
    if (idle_seconds <= 0) {
        return true;
    }
    std::lock_guard<std::mutex> lk(mutex);
    return ggml_time_us() - t_last_activity >= int64_t(idle_seconds) * 1000000;
}

bool server_prompt_cache_disk::is_committed(const server_tokens & tokens) const {
    std::lock_guard<std::mutex> lk(mutex);
    const std::string name = make_name(compat, tokens.get_hash());
    return std::any_of(entries.begin(), entries.end(), [&](const auto & e) {
        return e.name == name && !e.suspect && e.validated;
    });
}

void server_prompt_cache_disk::drain() {
    {
        std::lock_guard<std::mutex> lk(mutex);
        stopping = true;
        cv.notify_all();
    }

    // wake the permit waiters, they abandon acquisition (deferred, not error)
    if (permits) {
        permits->shutdown();
    }

    // the writers finish the queued jobs, they are all staged in RAM
    for (auto & w : writers) {
        w.join();
    }
    writers.clear();
}

template <typename T>
static void compat_add(std::string & buf, const T & value) {
    static_assert(std::is_trivially_copyable<T>::value, "T must be trivially copyable");
    buf.append((const char *) &value, sizeof(value));
}

static void compat_add(std::string & buf, const std::string & value) {
    compat_add(buf, (uint64_t) value.size());
    buf += value;
}

// a file is known by its path, size and time, reading a model to hash it takes too long
static void compat_add_file(std::string & buf, const std::string & path) {
    std::error_code ec;
    compat_add(buf, path);
    compat_add(buf, (uint64_t) (path.empty() ? 0 : fs::file_size(path, ec)));
    compat_add(buf, (int64_t)  (path.empty() ? 0 : fs::last_write_time(path, ec).time_since_epoch().count()));
}

std::string server_prompt_cache_disk_compat(const common_params & params, const llama_context * ctx_tgt, const llama_context * ctx_dft) {
    std::string buf;

    compat_add(buf, (uint32_t) LLAMA_STATE_SEQ_VERSION);
    compat_add(buf, (uint32_t) params.n_ctx);

    // the runtime layout fingerprint: recurrent config, ctx type and effective RoPE, which
    // the config fields below do not necessarily capture
    if (ctx_tgt) {
        compat_add(buf, llama_state_seq_compat_id(ctx_tgt));
    }
    if (ctx_dft) {
        compat_add(buf, llama_state_seq_compat_id(ctx_dft));
    }

    compat_add_file(buf, params.model.path);
    compat_add_file(buf, params.mmproj.path);
    compat_add_file(buf, params.speculative.draft.mparams.path);

    for (const auto & lora : params.lora_adapters) {
        compat_add_file(buf, lora.path);
        compat_add(buf, lora.scale);
    }

    for (const auto & cvec : params.control_vectors) {
        compat_add_file(buf, cvec.fname);
        compat_add(buf, cvec.strength);
    }
    compat_add(buf, params.control_vector_layer_start);
    compat_add(buf, params.control_vector_layer_end);

    compat_add(buf, (int32_t) params.cache_type_k);
    compat_add(buf, (int32_t) params.cache_type_v);
    compat_add(buf, (uint8_t) params.swa_full);

    compat_add(buf, params.rope_freq_base);
    compat_add(buf, params.rope_freq_scale);
    compat_add(buf, (int32_t) params.rope_scaling_type);
    compat_add(buf, params.yarn_ext_factor);
    compat_add(buf, params.yarn_attn_factor);
    compat_add(buf, params.yarn_beta_fast);
    compat_add(buf, params.yarn_beta_slow);
    compat_add(buf, params.yarn_orig_ctx);

    return hash_sha256_hex(buf.data(), buf.size()).substr(0, 16);
}

//
// server_tokens
//

server_tokens::prompt_hash server_tokens::get_hash() const {
    std::string buf;
    const auto append = [&buf](const void * data, size_t len) {
        buf.append((const char *) data, len);
    };

    // the size first, so the media fields cannot pass for tokens
    const uint64_t n_tokens = tokens.size();
    append(&n_tokens, sizeof(n_tokens));
    append(tokens.data(), tokens.size() * sizeof(llama_token));

    for (const auto & [idx, chunk] : map_idx_to_media) {
        const std::string_view id = mtmd_input_chunk_get_id(chunk.get());
        const uint64_t fields[]   = { idx, mtmd_input_chunk_get_n_tokens(chunk.get()), id.size() };
        append(fields, sizeof(fields));
        append(id.data(), id.size());
    }

    return hash_sha256(buf.data(), buf.size());
}

//
// server_prompt_cache, the disk-facing methods
//

server_prompt_cache::~server_prompt_cache() = default;

void server_prompt_cache::save_to_disk(server_prompt_cache_state & state) {
    // the lora config is not a part of the prompt hash, the disk only holds the states made with the one at startup
    if (!disk) {
        return;
    }

    if (!are_lora_equal(state.prompt.lora, lora_disk)) {
        disk->note_skip_lora();
        return;
    }

    disk->save(state);
}

void server_prompt_cache::flush_to_disk() {
    if (!disk) {
        return;
    }

    for (auto & state : states) {
        save_to_disk(state);
    }
}

void server_prompt_cache::flush_new_to_disk() {
    if (!disk) {
        return;
    }

    for (auto it = states.begin(); it != states.end();) {
        // a queued job owns the snapshot, the state leaves the RAM cache and a later hit
        // restores it from the disk, a failed save keeps the buffers
        if (are_lora_equal(it->prompt.lora, lora_disk) && disk->save(*it)) {
            it = states.erase(it);
        } else {
            ++it;
        }
    }
}

void server_prompt_cache::pop_oldest() {
    if (disk && are_lora_equal(states.front().prompt.lora, lora_disk)) {
        disk->save(states.front());
    }

    states.pop_front();
}

void server_prompt_cache::load_from_disk(const server_prompt & prompt, const server_tokens & tokens_new, const std::vector<common_adapter_lora_info> & lora_new, int32_t n_ctx_slot) {
    if (lora_should_clear_cache(lora_disk, lora_new)) {
        return;
    }

    size_t lcp_best = lora_should_clear_cache(prompt.lora, lora_new) ? 0 : prompt.tokens.get_common_prefix(tokens_new);

    for (const auto & state : states) {
        if (!lora_should_clear_cache(state.prompt.lora, lora_new)) {
            lcp_best = std::max(lcp_best, state.prompt.tokens.get_common_prefix(tokens_new));
        }
    }

    server_prompt_cache_state state;
    if (disk->load(tokens_new, lcp_best, n_ctx_slot, state)) {
        // the same tokens are already in the RAM cache, the duplicate is dropped, the update() budget logic bounds the total
        bool dup = false;

        for (const auto & cur : states) {
            if (are_lora_equal(cur.prompt.lora, lora_disk) &&
                    cur.prompt.tokens.size() == state.prompt.tokens.size() &&
                    cur.prompt.tokens.get_common_prefix(state.prompt.tokens) == state.prompt.tokens.size()) {
                dup = true;
                break;
            }
        }

        if (!dup) {
            SRV_DBG("%s", "__TEST_TAG_PROMPT_CACHE_DISK_LOAD__\n");
            state.prompt.lora = lora_disk;
            states.push_back(std::move(state));
        }
    }
}
