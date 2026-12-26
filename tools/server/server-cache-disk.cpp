#include "server-cache-disk.h"

#include "common.h"
#include "hash/hash.h"
#include "llama.h"
#include "log.h"
#include "mtmd.h"

#include "../../src/llama-ext.h" // llama_state_seq_compat_id

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>

#ifdef _WIN32
# include <windows.h>
# include <io.h>
# include <process.h>
#else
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

// is_file_name with up to two trailing numeric dot-parts (pid, serial) and ".tmp", the pid
// keeps a fresh tmp of another process apart from a stale one
static bool is_file_name_tmp(const std::string & name) {
    static constexpr size_t len_tmp = 4; // ".tmp"

    if (name.size() <= len_tmp) {
        return false;
    }

    std::string stem = name.substr(0, name.size() - len_tmp);

    // the writer names tmps "{name}.cache.{pid}.{serial}.tmp": the trailing numeric
    // dot-parts are stripped, a stem without a numeric part is a tmp of its own
    for (int i = 0; i < 2; ++i) {
        const size_t dot = stem.rfind('.');
        if (dot == std::string::npos || dot + 1 == stem.size()
                || stem.find_first_not_of("0123456789", dot + 1) != std::string::npos) {
            break;
        }
        stem.erase(dot);
    }

    return is_file_name(stem);
}

// a tmp file older than this was left by a killed process
static const int64_t TMP_MAX_AGE_US = 10 * 1000 * 1000;

static int current_pid() {
#ifdef _WIN32
    return _getpid();
#else
    return getpid();
#endif
}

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

static void read_bytes(std::ifstream & in, void * data, size_t size) {
    in.read((char *) data, size);
    if (!in.good()) {
        throw std::runtime_error("unexpected end of file");
    }
}

static void read_bytes_crc(std::ifstream & in, void * data, size_t size, uint32_t & crc) {
    read_bytes(in, data, size);
    crc = crc32_update(crc, data, size);
}

static bool file_fsync(FILE * f) {
#ifndef _WIN32
    return fsync(fileno(f)) == 0;
#else
    return FlushFileBuffers((HANDLE) _get_osfhandle(_fileno(f))) != 0;
#endif
}

// reads the header and the tokens, the stream is left at the start of the state
static server_cache_disk_header read_header(std::ifstream & in, const std::string & compat, bool has_mtmd, server_prompt_cache_disk_entry & entry) {
    server_cache_disk_header header;
    read_bytes(in, &header, sizeof(header));

    if (header.magic != server_cache_disk_header().magic || header.version != server_cache_disk_header().version) {
        throw std::runtime_error("unsupported file version");
    }

    const uint64_t size_file = sizeof(header) + header.size_tokens + header.size_main + header.size_drft + header.size_checkpoints;

    if (header.size_tokens % sizeof(llama_token) != 0 || size_file != entry.size) {
        throw std::runtime_error("invalid header");
    }

    llama_tokens tokens_data(header.size_tokens / sizeof(llama_token));
    uint32_t crc_tokens = 0;
    read_bytes_crc(in, tokens_data.data(), header.size_tokens, crc_tokens);

    if (crc_tokens != header.crc_tokens) {
        throw server_cache_disk_crc_error("crc mismatch in tokens");
    }

    entry.tokens = server_tokens::deserialize(tokens_data, has_mtmd);

    if (entry.tokens.size() != header.n_tokens || make_name(compat, entry.tokens.get_hash()) != entry.name) {
        throw std::runtime_error("the tokens do not match the file name");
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
    // the startup snapshot is taken under the lock for a consistent view
    if (!lock.acquire()) {
        SRV_WRN("%s", "failed to lock the disk prompt cache directory, do not share it with another server\n");
    } else {
        refresh();
        lock.close();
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
    entry_list known = std::move(entries);
    entries.clear();

    std::error_code ec;
    for (const auto & file : fs::directory_iterator(dir, ec)) {
        if (!file.is_regular_file(ec)) {
            continue;
        }

        const std::string name = file.path().filename().string();

        if (is_file_name_tmp(name)) {
            // another process may be mid-write, only the aged ones are stale
            const auto t_used = file.last_write_time(ec);
            if (fs::file_time_type::clock::now() - t_used > std::chrono::microseconds(TMP_MAX_AGE_US)) {
                fs::remove(file.path(), ec);
            }
            continue;
        }

        if (!is_file_name(name)) {
            continue;
        }

        server_prompt_cache_disk_entry entry;
        entry.name   = name;
        entry.size   = file.file_size(ec);
        entry.t_used = file.last_write_time(ec);

        if (string_starts_with(name, compat + "-")) {
            const auto it = std::find_if(known.begin(), known.end(), [&entry](const auto & cur) {
                return cur.name == entry.name && cur.size == entry.size;
            });

            if (it != known.end()) {
                // the header of a known file is not read again
                entry.tokens = std::move(it->tokens);
                entry.t_used = it->t_used; // the in-memory recency wins over the mtime
                entry.fp_valid       = it->fp_valid;
                entry.fp_tokens      = it->fp_tokens;
                entry.fp_main        = it->fp_main;
                entry.fp_drft        = it->fp_drft;
                entry.fp_checkpoints = it->fp_checkpoints;
                known.erase(it);
            } else {
                try {
                    std::ifstream in(file.path(), std::ios::binary);
                    read_header(in, compat, params.has_mtmd, entry);
                } catch (const server_cache_disk_crc_error & e) {
                    SRV_WRN("removing '%s': %s\n", name.c_str(), e.what());
                    stats.n_crc_errors++;
                    fs::remove(file.path(), ec);
                    continue;
                } catch (const std::exception & e) {
                    SRV_WRN("removing '%s': %s\n", name.c_str(), e.what());
                    fs::remove(file.path(), ec);
                    continue;
                }
            }
        }

        entries.push_back(std::move(entry));
    }

    entries.sort([](const auto & a, const auto & b) {
        return a.t_used < b.t_used;
    });

    dir_mtime = fs::last_write_time(dir, ec);
}

// the directory changed since the last scan, another process committed or removed files
bool server_prompt_cache_disk::refresh_if_dir_changed() {
    std::error_code ec;
    const auto t_dir = fs::last_write_time(dir, ec);

    if (!ec && t_dir == dir_mtime) {
        return false;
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

server_prompt_cache_disk::entry_list::iterator server_prompt_cache_disk::remove(entry_list::iterator it) {
    std::error_code ec;
    fs::remove(dir / it->name, ec);

    return entries.erase(it);
}

void server_prompt_cache_disk::touch(entry_list::iterator it) {
    // the mtime is the recency signal other processes and restarts see: promote the entry
    // there too, otherwise a restore is invisible globally and the LRU order drifts
    const auto t_now = fs::file_time_type::clock::now();
    std::error_code ec;
    fs::last_write_time(dir / it->name, t_now, ec);
    it->t_used = t_now;

    entries.splice(entries.end(), entries, it);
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

    // the global budget is additional: claim this job's MiB against the shared table,
    // fail-fast, a denied job is dropped and the caller keeps the state
    if (budget) {
        const size_t job_mib = (job.size_file + (1024ull*1024ull) - 1) / (1024ull*1024ull);
        job.budget_claim = budget->try_acquire(job_mib);
        if (job.budget_claim.seq == 0) {
            stats.n_writes_dropped++;
            return false;
        }
    }

    for (auto it = jobs_pending.begin(); it != jobs_pending.end();) {
        if (it->name == job.name) {
            jobs_pending_size -= it->size_file;
            if (budget) {
                budget->release(it->budget_claim);
            }
            it = jobs_pending.erase(it);
        } else {
            ++it;
        }
    }

    // the queue is bounded with the writing batch, the oldest jobs are dropped to make
    // room: they are re-derivable
    while (!jobs_pending.empty() && jobs_pending_size + writing_size + job.size_file > ram_budget) {
        SRV_TRC(" - write queue is full, dropping the oldest job '%s'\n", jobs_pending.front().name.c_str());
        jobs_pending_size -= jobs_pending.front().size_file;
        if (budget) {
            budget->release(jobs_pending.front().budget_claim);
        }
        // a deferred job can sit here with its name in names_writing, free the identity with it
        names_writing.erase(jobs_pending.front().name);
        jobs_pending.pop_front();
        stats.n_writes_dropped++;
    }

    job.t_queued = ggml_time_us();

    const std::string job_name = job.name; // the job is moved below, the trace needs the name
    jobs_pending_size += job.size_file;
    jobs_pending.push_back(std::move(job));
    t_last_activity = ggml_time_us();
    cv.notify_all();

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

        const size_t n_prefix_cur = tokens.get_common_prefix(it->tokens);

        // don't trash large prompts
        if (n_prefix_cur < 0.25f * n_cur) {
            continue;
        }

        if (n_prefix_cur > n_prefix_best) {
            n_prefix_best = n_prefix_cur;
            it_best       = it;
        }
    }

    return it_best;
}

bool server_prompt_cache_disk::has_better(const server_tokens & tokens, size_t n_prefix_min, size_t n_tokens_max) {
    // the read path takes no directory lock, the index lock is enough
    std::lock_guard<std::mutex> lk(mutex);

    if (find(tokens, n_prefix_min, n_tokens_max) != entries.end()) {
        return true;
    }

    // a write-idle replica must see the files the other replicas committed
    refresh_if_dir_changed();

    return find(tokens, n_prefix_min, n_tokens_max) != entries.end();
}

bool server_prompt_cache_disk::load(const server_tokens & tokens, size_t n_prefix_min, size_t n_tokens_max, server_prompt_cache_state & state) {
    // the read path takes no directory lock, the index lock is enough: the files are immutable
    std::lock_guard<std::mutex> lk(mutex);

    auto it = find(tokens, n_prefix_min, n_tokens_max);
    if (it == entries.end()) {
        // a write-idle replica must see the files the other replicas committed
        refresh_if_dir_changed();

        it = find(tokens, n_prefix_min, n_tokens_max);
        if (it == entries.end()) {
            return false;
        }
    }

    SRV_TRC(" - found better prompt on disk with length %zu\n", it->tokens.size());

    if (read(it, state)) {
        return true;
    }

    // the file was broken and removed, another match may still be there
    refresh();

    it = find(tokens, n_prefix_min, n_tokens_max);
    if (it == entries.end()) {
        return false;
    }

    return read(it, state);
}

bool server_prompt_cache_disk::read(entry_list::iterator it, server_prompt_cache_state & state) {
    server_prompt_cache_state res;

    const std::string name = it->name;

    in_use.insert(name);
    struct in_use_guard {
        std::set<std::string> & in_use;
        const std::string & name;
        ~in_use_guard() { in_use.erase(name); }
    } in_use_guard { in_use, name };

    const int64_t t_start = ggml_time_us();

    try {
        std::ifstream in(dir / name, std::ios::binary);
        if (!in.is_open()) {
            SRV_TRC(" - '%s' is gone\n", name.c_str());
            return false;
        }

        server_prompt_cache_disk_entry cur;
        cur.name = name;
        cur.size = it->size;
        const auto header = read_header(in, compat, params.has_mtmd, cur);

        res.prompt.tokens = std::move(cur.tokens);

        res.data.main = std::make_shared<common_state_data>();
        res.data.drft = std::make_shared<common_state_data>();
        res.data.main->resize(header.size_main);
        res.data.drft->resize(header.size_drft);

        uint32_t crc_main = 0, crc_drft = 0;
        read_bytes_crc(in, res.data.main->data(), header.size_main, crc_main);
        read_bytes_crc(in, res.data.drft->data(), header.size_drft, crc_drft);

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
            read_bytes(in, &ckpt_header, sizeof(ckpt_header));
            crc_checkpoints = crc32_update(crc_checkpoints, &ckpt_header, sizeof(ckpt_header));

            size_checkpoints += sizeof(ckpt_header) + ckpt_header.size_tgt + ckpt_header.size_dft + ckpt_header.size_spec;
            if (size_checkpoints > header.size_checkpoints) {
                throw std::runtime_error("invalid checkpoint size");
            }

            auto ckpt = std::make_shared<common_prompt_checkpoint>();
            ckpt->n_tokens = ckpt_header.n_tokens;
            ckpt->pos_min  = ckpt_header.pos_min;
            ckpt->pos_max  = ckpt_header.pos_max;
            ckpt->data_tgt.resize(ckpt_header.size_tgt);
            ckpt->data_dft.resize(ckpt_header.size_dft);
            ckpt->data_spec.resize(ckpt_header.size_spec);

            const auto read_crc = [&in, &crc_checkpoints](void * data, size_t size) {
                read_bytes(in, data, size);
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
    } catch (const server_cache_disk_crc_error & e) {
        SRV_WRN("removing '%s': %s\n", name.c_str(), e.what());
        stats.n_crc_errors++;
        remove(it);
        return false;
    } catch (const std::bad_alloc & e) {
        SRV_ERR("failed to allocate memory for '%s': %s\n", name.c_str(), e.what());
        return false;
    } catch (const std::exception & e) {
        SRV_WRN("removing '%s': %s\n", name.c_str(), e.what());
        remove(it);
        return false;
    }

    SRV_INF("loaded prompt with %zu tokens from disk, %.3f MiB, '%s'\n", it->tokens.size(), it->size / (1024.0 * 1024.0), name.c_str());

    stats.n_loads++;
    stats.size_loaded += it->size;
    stats.t_load      += ggml_time_us() - t_start;

    touch(it);

    state = std::move(res);

    return true;
}

void server_prompt_cache_disk::janitor(bool evict) {
    std::error_code ec;

    struct victim {
        std::string name;
        size_t size;
    };

    // the in-memory index stands in for a directory scan, it is refreshed at the start of each batch
    std::vector<victim> victims_evict;
    std::vector<victim> victims_ttl;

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
                    victims_evict.push_back({ entry.name, entry.size });
                    occupied -= entry.size;
                }
            }
        }

        if (params.ttl_seconds > 0) {
            const auto t_thold = fs::file_time_type::clock::now() - std::chrono::seconds(params.ttl_seconds);

            for (const auto & entry : entries) {
                if (entry.t_used < t_thold) {
                    victims_ttl.push_back({ entry.name, entry.size });
                }
            }
        }
    }

    if (victims_evict.empty() && victims_ttl.empty()) {
        return;
    }

    if (!lock.acquire([&] { return !stopping; })) {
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
    {
        std::lock_guard<std::mutex> lk(mutex);
        refresh();

        victims_evict.clear();
        victims_ttl.clear();

        size_t occupied = jobs_pending_size + writing_size;
        for (const auto & entry : entries) {
            // charged in writing_size already, counting it twice would over-count
            if (names_writing.count(entry.name) > 0) {
                continue;
            }
            occupied += entry.size;
        }
        for (const auto & file : fs::directory_iterator(dir, ec)) {
            if (!file.is_regular_file(ec)) {
                continue;
            }
            const std::string name = file.path().filename().string();
            if (!is_file_name_tmp(name)) {
                continue;
            }
            // this process's own tmp files are already counted via writing_size: the pid is
            // the trailing numeric dot-part, or the one before an optional serial
            const std::string stem = name.substr(0, name.size() - 4);
            bool own_tmp = false;
            size_t part_end = stem.size();
            for (int i = 0; i < 2 && part_end > 0; ++i) {
                const size_t dot = stem.rfind('.', part_end - 1);
                if (dot == std::string::npos) {
                    break;
                }
                if (stem.substr(dot + 1, part_end - dot - 1) == std::to_string(current_pid())) {
                    own_tmp = true;
                    break;
                }
                part_end = dot;
            }
            if (own_tmp) {
                continue;
            }
            const auto t_used = file.last_write_time(ec);
            if (fs::file_time_type::clock::now() - t_used <= std::chrono::microseconds(TMP_MAX_AGE_US)) {
                occupied += file.file_size(ec);
            }
        }

        if (evict && limit_size > 0) {
            for (const auto & entry : entries) {
                if (occupied <= limit_size) {
                    break;
                }

                if (in_use.count(entry.name) == 0) {
                    victims_evict.push_back({ entry.name, entry.size });
                    occupied -= entry.size;

                    SRV_TRC(" - making room on disk, removing '%s' (size = %.3f MiB)\n", entry.name.c_str(), entry.size / (1024.0 * 1024.0));
                }
            }
        }

        if (params.ttl_seconds > 0) {
            const auto t_thold = fs::file_time_type::clock::now() - std::chrono::seconds(params.ttl_seconds);

            for (const auto & entry : entries) {
                if (entry.t_used < t_thold) {
                    victims_ttl.push_back({ entry.name, entry.size });
                }
            }
        }
    }

    for (const auto & v : victims_evict) {
        fs::remove(dir / v.name, ec); // a concurrent eviction of the same file is benign
    }

    for (const auto & v : victims_ttl) {
        fs::remove(dir / v.name, ec);
    }

    lock.close();

    std::lock_guard<std::mutex> lk(mutex);

    for (const auto & v : victims_evict) {
        entries.remove_if([&v](const auto & e) { return e.name == v.name; });
    }

    for (const auto & v : victims_ttl) {
        entries.remove_if([&v](const auto & e) { return e.name == v.name; });
    }

    if (!victims_evict.empty()) {
        stats.n_evictions += victims_evict.size();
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

    const fs::path path     = dir / job.name;
    // the serial keeps the tmp names of concurrent writers of one process apart
    const fs::path path_tmp = dir / (job.name + "." + std::to_string(current_pid()) + "." + std::to_string(next_tmp_serial.fetch_add(1)) + ".tmp");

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

    // an identical state is already committed: the rewrite is redundant, the newest valid
    // state is the one on disk. the fingerprint compares the full content CRCs, not the
    // name alone, a state that legitimately differs under the same name is still written
    bool dedup = false;
    {
        std::lock_guard<std::mutex> lk(mutex);
        for (const auto & e : entries) {
            if (e.name == job.name && e.fp_valid && e.size == job.size_file
                    && e.fp_tokens      == job.header.crc_tokens
                    && e.fp_main        == job.header.crc_main
                    && e.fp_drft        == job.header.crc_drft
                    && e.fp_checkpoints == job.header.crc_checkpoints) {
                stats.n_writes_dedup++;
                dedup = true;
                break;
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
    FILE * f = fopen(path_tmp.string().c_str(), "wb");

    if (f == nullptr) {
        SRV_ERR("failed to open '%s': %s\n", path_tmp.string().c_str(), std::strerror(errno));

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return write_outcome::retry;
    }

#ifndef _WIN32
    fs::permissions(path_tmp, fs::perms::owner_read | fs::perms::owner_write, ec);
#endif

    bool ok = fwrite(&job.header, sizeof(job.header), 1, f) == 1;
    ok = ok && fwrite(job.tokens_data.data(), 1, job.tokens_data.size(), f) == job.tokens_data.size();
    ok = ok && fwrite(job.main->data(),       1, job.main->size(),       f) == job.main->size();
    ok = ok && fwrite(drft.data(),            1, drft.size(),            f) == drft.size();

    for (const auto & ckpt : job.checkpoints) {
        const server_cache_disk_checkpoint ckpt_header = make_ckpt_header(*ckpt);

        ok = ok && fwrite(&ckpt_header, sizeof(ckpt_header), 1, f) == 1;
        ok = ok && fwrite(ckpt->data_tgt.data(),  1, ckpt_header.size_tgt,  f) == ckpt_header.size_tgt;
        ok = ok && fwrite(ckpt->data_dft.data(),  1, ckpt_header.size_dft,  f) == ckpt_header.size_dft;
        ok = ok && fwrite(ckpt->data_spec.data(), 1, ckpt_header.size_spec, f) == ckpt_header.size_spec;
    }

    fflush(f);
    ok = ok && file_fsync(f);
    fclose(f);

    if (server_kv_trace()) {
        SRV_DBG("__KV_TRACE__ write+fsync '%s' us=%lld ok=%d\n", job.name.c_str(),
                (long long) (ggml_time_us() - t_io0), (int) ok);
    }

    if (!ok) {
        SRV_ERR("failed to write '%s'\n", path_tmp.string().c_str());
        fs::remove(path_tmp, ec);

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
        fs::remove(path_tmp, ec);

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return write_outcome::drop; // a retry cannot fix the job data
    }

    // the eviction waits for the rename, a failed write must not remove healthy entries
    janitor(false);

    if (params.min_free_mib > 0 && !check_min_free(dir, params.min_free_mib)) {
        SRV_WRN(" - not enough free disk space for '%s', skipping\n", job.name.c_str());
        fs::remove(path_tmp, ec);

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return write_outcome::retry;
    }

    // the directory lock is held only for the prefix dedup and the rename
    const int64_t t_lock0 = server_kv_trace() ? ggml_time_us() : 0;
    if (!lock.acquire([&] { return !stopping; })) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            SRV_WRN("%s", "failed to lock the disk prompt cache directory, do not share it with another server\n");
        }
        fs::remove(path_tmp, ec);

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return write_outcome::retry;
    }

    {
        std::lock_guard<std::mutex> lk(mutex);

        // the saved prompt replaces the prompts that are its strict prefixes
        for (auto it = entries.begin(); it != entries.end();) {
            const size_t n_cur = it->tokens.size();
            if (0 < n_cur && n_cur < job_tokens.size() && job_tokens.get_common_prefix(it->tokens) == n_cur) {
                SRV_TRC(" - removing obsolete prompt with length %zu from disk, '%s'\n", n_cur, it->name.c_str());
                it = remove(it);
            } else {
                ++it;
            }
        }
    }

    if (server_kv_trace()) {
        SRV_DBG("__KV_TRACE__ dir lock us=%lld\n", (long long) (ggml_time_us() - t_lock0));
    }

    fs::rename(path_tmp, path, ec);
    lock.close();

    if (ec) {
        SRV_ERR("failed to rename '%s': %s\n", path_tmp.string().c_str(), ec.message().c_str());
        fs::remove(path_tmp, ec);

        std::lock_guard<std::mutex> lk(mutex);
        stats.n_writes_dropped++;
        return write_outcome::retry;
    }

    // the state is committed, the eviction of the older entries is safe now
    janitor();

    std::lock_guard<std::mutex> lk(mutex);

    entries.remove_if([&job](const auto & e) { return e.name == job.name; });

    server_prompt_cache_disk_entry entry;
    entry.name   = job.name;
    entry.size   = job.size_file;
    entry.t_used = fs::last_write_time(path, ec);
    entry.tokens = std::move(job_tokens);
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
        size_t batch_size = 0;
        std::function<void()> handoff;
        size_t n_dropped = 0;

        {
            std::unique_lock<std::mutex> lk(mutex);
            cv.wait_for(lk, std::chrono::seconds(1), [this] { return stopping.load(); });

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

                // the batch is written idle_seconds after the oldest job was queued,
                // sustained load must not starve the writer
                if (params.idle_seconds > 0 && ggml_time_us() - jobs_pending.front().t_queued < int64_t(params.idle_seconds)*1000000) {
                    continue;
                }
            }

            jobs.swap(jobs_pending);
            jobs_pending_size = 0; // the swapped-out jobs are no longer pending
            for (const auto & j : jobs) {
                batch_size += j.size_file; // their tmp files occupy the disk while writing
                names_writing.insert(j.name);
            }
            writing_size += batch_size;
            n_writing++;

            if (server_kv_trace() && !jobs.empty()) {
                SRV_DBG("__KV_TRACE__ writer batch n=%zu wait_us=%lld\n", jobs.size(),
                        (long long) (ggml_time_us() - jobs.front().t_queued));
            }
        }

        {
            std::lock_guard<std::mutex> lk(mutex);
            refresh();
        }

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

        {
            std::lock_guard<std::mutex> lk(mutex);
            // it is the first unwritten job: the written ones leave names_writing, the
            // deferred rest goes back to the queue front
            for (auto jt = jobs.begin(); jt != it; ++jt) {
                names_writing.erase(jt->name);
            }
            // a retried job goes back to the queue, its claim is re-acquired, a denied one is dropped
            for (auto jt : retry_jobs) {
                const auto prompt_hash = jt->prompt_hash;
                bool dropped = false;

                if (budget) {
                    const size_t job_mib = (jt->size_file + (1024ull*1024ull) - 1) / (1024ull*1024ull);
                    jt->budget_claim = budget->try_acquire(job_mib);
                    dropped = jt->budget_claim.seq == 0;
                }

                if (dropped) {
                    stats.n_writes_dropped++;
                    if (write_dropped) {
                        write_dropped(prompt_hash);
                    }
                } else {
                    jobs_pending_size += jt->size_file;
                    jobs_pending.push_front(std::move(*jt));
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
    return std::any_of(entries.begin(), entries.end(), [&name](const auto & e) { return e.name == name; });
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
        if (disk->is_committed(it->prompt.tokens)) {
            ++it;
            continue;
        }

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
