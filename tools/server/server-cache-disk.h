#pragma once

#include "server-slot-sched.h"

#include "file-lock.h"
#include "server-kv-budget.h"
#include "server-kv-permit.h"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// persistent prompt cache tier on disk: the states dropped from the RAM cache are saved there
// and loaded back when needed, also after a restart

struct server_prompt_cache_disk_params {
    std::string dir;
    std::string compat; // 16 hex chars, changes when the saved states can no longer be used

    size_t limit_size   = 0;   // in bytes, 0 = no limit
    size_t ram_mib      = 512; // staging budget of the write queue, per process
    size_t global_ram_mib = 0; // cumulative KV staging cap across replicas, 0 = off
    size_t min_tokens   = 64;  // prompts with fewer tokens are not saved
    int    idle_seconds = 30;  // the writer waits this long after the activity that preceded the job, 0 = write immediately
    int    io_threads   = 1;   // writer threads sharing one queue, 1..8
    size_t min_free_mib = 0;   // skip the write when the free disk space is below this, 0 = off
    int    ttl_seconds  = 0;   // delete files older than this, 0 = off

    bool has_mtmd = false;

    // M7 permit coordination (rev E 3.5), parsed at the server-context setup
    std::vector<int> kv_cpus; // sorted CPUs of KV_CPU_RANGE, empty when unset
    bool kv_strict = false;
    int  kv_threads = 0;      // P, 0 = unset
};

// one file per prompt in a flat directory: {compat}-{prompt hash}.cache
// file: header | tokens | state | draft state | checkpoints

struct server_cache_disk_header {
    uint32_t magic   = 0x48434143; // "CACH"
    uint32_t version = 3; // to be increased when the file format changes

    uint64_t n_tokens      = 0;
    uint64_t n_checkpoints = 0;

    // in bytes
    uint64_t size_tokens      = 0; // server_tokens::serialize()
    uint64_t size_main        = 0;
    uint64_t size_drft        = 0;
    uint64_t size_checkpoints = 0; // headers included

    // CRC32 of the sections in file order
    uint32_t crc_tokens      = 0;
    uint32_t crc_main        = 0;
    uint32_t crc_drft        = 0;
    uint32_t crc_checkpoints = 0;
};
static_assert(sizeof(server_cache_disk_header) == 72, "unexpected header size");

struct server_cache_disk_checkpoint {
    int64_t n_tokens = 0;
    int32_t pos_min  = 0;
    int32_t pos_max  = 0;

    // in bytes
    uint64_t size_tgt  = 0;
    uint64_t size_dft  = 0;
    uint64_t size_spec = 0;
};
static_assert(sizeof(server_cache_disk_checkpoint) == 40, "unexpected checkpoint header size");

struct server_cache_disk_file_identity {
    size_t size = 0;

#ifdef _WIN32
    uint32_t volume_serial = 0;
    uint32_t index_high    = 0;
    uint32_t index_low     = 0;
#else
    uint64_t device = 0;
    uint64_t inode  = 0;
#endif
};

struct server_prompt_cache_disk_entry {
    std::string name;

    size_t size = 0; // in bytes
    server_cache_disk_file_identity identity;
    std::filesystem::file_time_type t_used;

    // empty for the files of another compat id, such files only count in the size limit
    server_tokens tokens;

    // content fingerprint of the committed file, for duplicate-write prevention.
    // fp_valid is false for entries scanned from the directory, their state is not read.
    // validation and the fingerprints are carried only across the same physical instance
    bool     fp_valid       = false;
    uint32_t fp_tokens      = 0;
    uint32_t fp_main        = 0;
    uint32_t fp_drft        = 0;
    uint32_t fp_checkpoints = 0;

    // a read proved this file cannot be used: a bad magic or version, a header that does not add
    // up, a section that runs past the end of the file, or a CRC mismatch. An operational failure,
    // a stale identity and a vanished file do NOT set it, they say nothing about the file. It is
    // not removed here, the read path holds no directory lock: find() skips the entry and a writer
    // reclaims the file at its next janitor pass, or from reclaim_suspects() when no write is queued
    bool     suspect   = false;
    bool     validated = false; // full payload validated or committed for this physical instance
};

struct server_prompt_cache_disk {
    explicit server_prompt_cache_disk(const server_prompt_cache_disk_params & params);
    ~server_prompt_cache_disk();

    // the files as of the last scan, another server can change them at any time
    const std::list<server_prompt_cache_disk_entry> & get_entries() const { return entries; }

    size_t size() const;

    server_prompt_cache_disk_stats get_stats() const;

    // counts a state the caller refused to save because of its lora config
    void note_skip_lora() {
        std::lock_guard<std::mutex> lk(mutex);
        stats.n_skips_lora++;
    }

    // stage the state for the writer thread, the state data is shared, never copied
    // returns false when the state is skipped or the queue is over the staging budget
    bool save(server_prompt_cache_state & state);
    bool save(server_prompt_cache_state && state);

    // loads the saved prompt that shares the longest prefix with the tokens
    // n_prefix_min: the saved prompt must share more tokens than this
    // n_tokens_max: longer saved prompts are skipped
    bool load(const server_tokens & tokens, size_t n_prefix_min, size_t n_tokens_max, server_prompt_cache_state & state);

    // true when a file has a better match than the RAM cache has, for the slot selection
    bool has_better(const server_tokens & tokens, size_t n_prefix_min, size_t n_tokens_max);

    // waits until the queued writes are done, the cache stays usable
    void flush();

    // true when the cache saw no activity for idle_seconds, <= 0 = always true
    bool is_idle(int idle_seconds) const;

    // observation only: true when a fully validated file of these exact tokens is indexed
    bool is_committed(const server_tokens & tokens) const;

    // waits for the writer threads to finish the queued writes, the cache is not usable after this
    void drain();

    // M7 handoff: the sweep hands the extraction + staging to a writer thread so the
    // serving thread never runs it, the claim is taken synchronously at enqueue
    // (rev E 3.8). Returns false when a sleep/exit cancel is in progress
    bool queue_handoff(std::function<void()> fn);

    // handoffs queued + running, the dispatch defers while it is > 0
    // must stay a lock-free atomic read: defer_if_handoff() reads it under mutex_tasks, a lock
    // here would nest the disk mutex under the queue lock
    int handoffs_in_flight() const { return n_handoffs_in_flight.load(); }

    // fires when a handoff clears its claim, the queue retries the tasks the
    // claim gate deferred, no slot release event comes for an idle slot
    std::function<void()> handoff_done;

    // fires on a writer thread when a job is dropped for good, the argument is the prompt
    // hash of the lost state, the sweep signature of its slot must be invalidated
    std::function<void(const server_tokens::prompt_hash &)> write_dropped;

    // sleep/exit: refuse new handoffs, the queued ones are dropped and the sync save
    // loop covers them, waits for the running ones and their callbacks to finish
    void cancel_handoffs();

private:
    struct write_job {
        std::string name;
        size_t size_file = 0;
        server_cache_disk_header header;

        std::vector<char> tokens_data;
        // immutable shared ownership of the extracted snapshot, same pattern as the
        // checkpoints: the writer keeps the buffers alive without a multi-GiB copy
        std::shared_ptr<const common_state_data> main;
        std::shared_ptr<const common_state_data> drft;
        std::list<std::shared_ptr<const common_prompt_checkpoint>> checkpoints;

        int64_t t_queued = 0; // when save() queued the job

        // the activity stamp the writer gate compares against: the last activity before this job
        // was queued, so a snapshot that already satisfied the idle policy is not made to wait
        // through it a second time. 0 means no stamp, the gate then falls back to t_queued
        int64_t t_gate = 0;

        // the prompt hash, for the sweep-signature invalidation of a final drop
        server_tokens::prompt_hash prompt_hash{};

        // write attempts made so far, a transient failure gets one retry
        int n_attempts = 0;

        // claim against the global staging budget, seq 0 when the budget is off
        server_kv_budget::claim budget_claim;
    };

    using entry_list = std::list<server_prompt_cache_disk_entry>;

    // reads the directory again without holding the cache mutex
    void refresh();

    // re-scans when the directory mtime changed since the last scan
    bool refresh_if_dir_changed();

    // the prompts are compared by their tokens in RAM, no file is read
    entry_list::iterator find(const server_tokens & tokens, size_t n_prefix_min, size_t n_tokens_max);

    // the classes of a failed read, the caller decides on a retry from them. broken is a verdict
    // on the file and quarantines the entry, io_error is not: an operational failure leaves the
    // entry as it is, the file may well be good and a later read succeed
    enum class read_outcome { ok, gone, stale, broken, io_error, no_memory };

    // reads the file of that name: the entry is re-found under the mutex, the bulk read runs
    // outside it, no iterator crosses that boundary. Only a verdict on the file marks the entry
    // suspect, a stale identity and an operational failure do not, the file they met can be a
    // valid newer commit or a perfectly good one. Nothing is unlinked on any path, the read path
    // holds no directory lock
    read_outcome read(const std::string & name, server_prompt_cache_state & state);

    // reclaims the suspect files of the index from a writer thread. A replica that never queues a
    // write has no other reclamation trigger, and without this a file it quarantined stays on its
    // disk for the life of the process
    void reclaim_suspects();

    // reclaims the tmp files of writers that are gone from a writer thread. Age is not the proof,
    // the pid of the writer is: a slow writer is still writing and keeps its tmp file
    void sweep_orphan_tmps();

    // the result of a removal: absent means the index held no entry for that name, nothing was
    // unlinked. already_gone means the unlink found nothing to unlink, another process removed the
    // file first. kept means the path does not hold the file the index describes, either a newer
    // commit by another process or no file at all, it is then left alone. failed means the unlink
    // did not go through. A removed or kept indexed instance is erased, the next scan re-indexes
    // what is left
    enum class remove_result { removed, absent, already_gone, kept, failed };

    // unlinks the file of that name and erases its index entry, the caller holds the directory
    // lock: the directory lock is what makes the revalidation below hold, no
    // cooperating writer can replace the file between the check and the unlink. A kept file is
    // logged as a trace, a failed unlink is reported by the caller as one summary line per pass
    remove_result remove(const std::string & name, const server_cache_disk_file_identity & expected);

    // marks the entry of that name as the most recently used one
    void touch(const std::string & name, const server_cache_disk_file_identity & expected);

    // marks the entry only if the same physical instance still has the failed read's identity
    void mark_suspect(const std::string & name, const server_cache_disk_file_identity & expected);

    void writer_loop();

    // runs one handoff on a permit, the claim is dropped after it, deferred when the
    // permit capacity is unavailable at a sleep/exit
    void run_handoff(std::function<void()> fn);

    // round-robin over the permit slots, all are tried before parking on one so a
    // contended slot does not head-of-line block the others (rev E 3.2)
    bool acquire_permit(int & slot_out, bool blocking);

    // the result of a write attempt: committed or deduped, transient failure worth one
    // retry, final failure
    enum class write_outcome { done, retry, drop };

    // budget eviction + ttl cleanup, evict = false runs the ttl and the suspect passes, stale tmp
    // files are handled by refresh()
    void janitor(bool evict = true);

    // tmp write + fsync outside the lock, then prefix dedup + rename under the lock
    write_outcome write_job_to_disk(write_job & job);

    static bool check_min_free(const std::filesystem::path & dir, size_t min_free_mib);

    server_prompt_cache_disk_params params;

    std::filesystem::path dir;
    std::string compat;
    size_t limit_size;
    size_t ram_budget;

    entry_list entries; // oldest first

    // the directory mtime at the last scan, a change means another process wrote files
    std::filesystem::file_time_type dir_mtime{};

    // files this process is reading, reference counted: the janitor does not evict them, and a
    // reader finishing does not drop the protection of a reader that is still active
    std::unordered_map<std::string, int> in_use;

    mutable std::mutex mutex;
    std::mutex refresh_mutex;
    std::condition_variable cv;

    std::list<write_job> jobs_pending;
    size_t jobs_pending_size = 0; // in bytes, bounded by ram_budget
    size_t writing_size = 0; // in bytes, the jobs the writer threads are working on, their tmp files are on disk
    std::atomic<int> n_writing = 0; // jobs a writer thread is working on
    int64_t t_last_activity     = 0;
    std::atomic<bool> stopping = false;

    std::vector<std::thread> writers;

    // M7 global persistence-worker cap, null when all KV placement vars are unset
    std::unique_ptr<server_kv_permit_pool> permits;

    // global staging RAM cap, null when LLAMA_PERSISTENT_KV_RAM_MB is unset
    std::unique_ptr<server_kv_budget> budget;

    std::list<std::function<void()>> handoffs; // M7 handoffs, one runs at a time
    std::atomic<int> n_handoffs_in_flight = 0; // claim: queued + running handoffs
    std::atomic<bool> handoff_cancel = false;  // sleep/exit, set before the drain
    bool handoff_busy = false; // a handoff is running, guarded by the mutex
    // a handoff callback is running, guarded by the mutex
    std::atomic<int> n_handoff_callbacks_in_flight = 0;
    std::atomic<int> permit_slot_rr = 0;

    // identities with a job in flight, save() refuses to queue a duplicate so only one
    // job per identity is ever writing and renaming
    std::set<std::string> names_writing;

    // directory fsyncs that failed after a successful rename: the file is published, only the
    // durability of its entry is unproven. Counted because the failure repeats on every commit
    std::atomic<uint64_t> n_dir_sync_failed { 0 };

    // the idle reclamation gate: set when a suspect appears in the index, cleared when a sweep
    // finds none left. A replica with nothing to reclaim does no sweep at all
    std::atomic<bool> suspects_pending { false };

    // the earliest next sweep after one that left suspects behind, 0 = a sweep is due now.
    // It bounds the retries of a file that could not be reclaimed, without polling
    std::atomic<int64_t> t_suspect_retry { 0 };

    // the earliest next sweep of the orphan tmp files, 0 = a sweep is due now
    std::atomic<int64_t> t_tmp_sweep { 0 };

    common_file_lock lock;

    server_prompt_cache_disk_stats stats;
};

struct server_queue;

// the queue-side state the disk cache callbacks act on: they call pop_deferred_tasks() on the
// queue, and append dropped writes to sweep_drops. Held by the server context, it outlives the
// disk cache, which is rebuilt on every load
struct server_disk_callback_deps {
    server_queue * queue = nullptr;
    std::mutex * sweep_drop_mutex = nullptr;
    std::vector<server_tokens::prompt_hash> * sweep_drops = nullptr;

    // set from server_kv_new_config(): the retry is wired only when a KV_CPU_RANGE, KV_CPU_STRICT
    // or KV_THREADS var is set, legacy configs run without it
    bool handoff_retry = false;
};

// wires the disk cache callbacks: a handoff completion retries the tasks its claim gate
// deferred, a write dropped for good invalidates the sweep signature of its slot so the
// next sweep re-extracts it. A free function so the registration can be exercised
// without a full server context
// call it on the thread that owns the disk cache, while no writer holds a job: it assigns the
// std::function members the writer threads read
void server_register_disk_cache_callbacks(server_prompt_cache_disk & disk, const server_disk_callback_deps & deps);

// id of everything that makes a saved state unusable when it changes
// ctx_tgt/ctx_dft: the live contexts when available, their state layout fingerprint joins the id
std::string server_prompt_cache_disk_compat(const common_params & params, const llama_context * ctx_tgt, const llama_context * ctx_dft = nullptr);
