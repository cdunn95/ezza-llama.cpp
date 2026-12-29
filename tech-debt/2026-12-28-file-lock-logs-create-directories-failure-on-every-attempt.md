# common_file_lock::acquire() calls create_directories() unconditionally and logs an error on every attempt, independent of contention

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An independent senior trace of the persistent-KV sweep and lock path, 2026-12-28. A precise task identifier was not supplied to the recorder and is marked UNKNOWN. Not being fixed in scope.
- Affected path / symbol: the common file-lock implementation, common/file-lock.cpp, `common_file_lock::acquire()` - located by the prior reader at lines 133-143, with the specific `create_directories()` error site at line 139. Caller: `sweep_orphan_tmps()` in tools/server/server-cache-disk.cpp.
  LINE NUMBERS ARE POINT-IN-TIME AND UNRELIABLE. common/file-lock.cpp and server-cache-disk.cpp have been edited by other engineers during this workstream, and a senior agent was reading server-cache-disk.cpp when this was recorded. The mechanism, not the line numbers, is the durable part. The recorder opened neither file.
- Confidence: CONFIRMED BY DIRECT READ, as supplied. The recorder opened no source file and re-derived nothing.
- Observed evidence: Transcribed as supplied.

  `acquire()` calls `create_directories()` UNCONDITIONALLY on every attempt, and logs an error when that fails. So a persistently un-creatable cache directory produces ONE LOG ERROR PER ATTEMPT, REGARDLESS of whether the flock itself is contended.

  `status::busy` returns BEFORE ANY `LOG_ERR`, so ordinary contention is QUIET. That is the correct behaviour and it is recorded here to fix the boundary: this defect is not about contention being noisy.

  There are THREE ERROR LOG SITES:
    1. open failure;
    2. flock failure with something other than EWOULDBLOCK/EAGAIN/EACCES;
    3. `create_directories()` failure.

  The third is the one that fires per attempt.

- Likely impact: Log volume under a persistent directory-creation failure, and an INACCURATE MENTAL MODEL of the sweep's contention behaviour. The second half is the more useful one: a reader who sees an error on every sweep will infer contention where there is none, because the log line does not distinguish the two.

## Context recorded as UNDER INVESTIGATION, not as a finding

`acquire()` also calls `std::unique_lock<std::mutex> lk(mtx)` BEFORE `try_lock()`, and on success leaves `mtx` LOCKED until `close()` re-acquires and releases it. The header documents this: "acquire() keeps this mutex locked until close() on the same thread."

A consequence is UNDER INVESTIGATION BY ANOTHER AGENT: the sweep's "single non-blocking attempt" intent MAY NOT BE ACHIEVED, because a second thread blocks on `mtx` and never reaches `try_lock()`.

THAT IS RECORDED AS UNDER INVESTIGATION, NOT AS A FINDING. It is somebody else's active assignment and it is NOT resolved here. The recorder took no position on it, ran no analysis on it, and it must not be cited as settled in either direction. If that investigation concludes, this record's context paragraph should be updated to point at the conclusion rather than restating the question.

The reason it appears in this record at all is adjacency: both this defect and that question concern what `acquire()` does on a single call, and a reader fixing the log volume needs to know the mutex behaviour is contested territory and not a stable assumption to build on.

## Relationship to the existing same-function record

2026-12-27-file-lock-acquire-no-attempt-cap.md is about the SAME FUNCTION and was read in full before writing this one. It is a DIFFERENT DEFECT and is not duplicated here.

  - That record's subject: the `case status::busy:` branch sleeps a flat 100 ms between attempts, with no initial short backoff and no attempt cap, so it exits only on success, on `status::error`, or when `keep_waiting` returns false. Impact: unbounded worst-case wait and roughly 50 ms expected added latency per contended acquisition, across server-service.cpp, common/hf-cache.cpp, common/download.cpp and the disk cache.
  - This record's subject: `create_directories()` being called on EVERY attempt and its failure logged every time. Impact: log volume, and a misleading inference about contention.

Same function, same caller family, different branch, different impact, different fix. They are cross-referenced rather than merged, because a fix to the poll cadence would not change the per-attempt `create_directories()` call, and a fix to the logging would not change the cadence. Do not append this record's material to the older file as though it were an addendum to that defect.

- Why outside scope: It is not one of the authorized work items, and common/file-lock.cpp is SHARED BY FOUR COMPONENTS - the same reason the older same-function record was left deferred. Changing what it logs changes operator-visible behaviour for all four callers, which needs its own owner, review and test.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Not to be done from this record

- Do not resolve the `mtx`-locked-until-`close()` question. It is under investigation by another agent and is recorded here as unsettled.
- Do not read this as contention being noisy. `status::busy` returns before any `LOG_ERR`; ordinary contention is quiet.
- Do not fold this into 2026-12-27-file-lock-acquire-no-attempt-cap.md. Same function, different defect, different fix.
- Do not change the lock's logging on the strength of this record. Four components share this file.

Recorder's dedup note (2026-12-28, recording segment): checked this directory before creating this file. Searches covered `create_directories`, `file-lock`, `flock`, `dir_lock`, `common_file_lock`, `sweep_orphan_tmps`, `per attempt`, "one log error", `LOG_ERR`, "un-creatable", "directory creation", `status::busy` and `EWOULDBLOCK`.

`create_directories`, "per attempt", "one log error", `LOG_ERR`, "un-creatable", "directory creation", `EWOULDBLOCK` and `dir_lock` ALL returned ZERO hits. NO existing record covers this defect. A new file was created rather than an append.

The one term that hit, read in full and rejected as a duplicate:
  - `status::busy` hits 2026-12-27-file-lock-acquire-no-attempt-cap.md, which is about the same function's busy branch - no attempt cap, flat 100 ms poll, unbounded worst-case wait. Its Likely impact is latency; this record's is log volume and a wrong inference about contention. It does not mention `create_directories()`, and this record does not restate its subject. Relationship section above.

Also checked for the mutex context, since it must not already be settled somewhere: "keeps this mutex locked", `unique_lock`, "until close()" and "second thread" ALL returned ZERO hits directory-wide. The only `blocks on` hit is 2026-12-28-d6-dram-under-charge-premise-refuted.md, which is a refuted-premise record about DRAM accounting and has nothing to do with the file lock. So the under-investigation question above genuinely has no prior record, and none was created for it - it is not mine to record as a finding.

No fix is proposed, implied or admissible from this record.

## CORRECTION 2026-12-28 - the mtx question is RESOLVED. The original passage was CORRECT about the mechanism and INCOMPLETE about its scope.

READ THIS FIRST. The passage above titled "Context recorded as UNDER INVESTIGATION, not as a finding" is PRESERVED VERBATIM above and is NOT deleted, rewritten or paraphrased. It records what was believed at the time and when. This section records what is now known. WHERE THE TWO DISAGREE, THIS SECTION IS CURRENT.

The original wording said the sweep's "single non-blocking attempt" intent MAY NOT BE ACHIEVED because a second thread blocks on `mtx` and never reaches `try_lock()`, and that it must not be cited as settled in either direction. IT IS NOW SETTLED. An independent senior agent reached the conclusion below with code evidence. The recorder did not investigate it, opened no source file and re-derived nothing.

- Confidence: CONFIRMED by an independent senior agent with code evidence. This is an upgrade from the original passage's "UNDER INVESTIGATION", not a restatement of it.

### 1. What the original observation got right

`common_file_lock::acquire()` DOES take `std::unique_lock<std::mutex> lk(mtx)` before `try_lock()`, and on success deliberately leaves that mutex LOCKED until `close()` re-acquires and releases it. The header documents this: "acquire() keeps this mutex locked until close() on the same thread."

THAT PART OF THE ORIGINAL OBSERVATION WAS CORRECT and stands without qualification.

### 2. What it missed: the mutex is PER CACHE OBJECT, not process-wide

`server_prompt_cache_disk` declares `common_file_lock lock;` as a NON-STATIC MEMBER, and the constructor initialises it as `lock((this->dir / ".lock").string())`.

THERE IS NO PROCESS-WIDE LOCK INSTANCE. Each cache object therefore has ITS OWN MUTEX **and** ITS OWN FILE DESCRIPTOR.

This is the correction. The original passage reasoned about `mtx` as though it were a single process-wide object, which made the blocking consequence look like a global property of `acquire()`. It is not global: it is a property of each cache object.

### 3. Consequence for contention - the busy path IS reachable inside one process

  - Threads sharing ONE cache object DO block at `mtx` and never reach `try_lock()`. The original passage was right about this case.
  - Threads using a DIFFERENT cache object have a DIFFERENT mutex, so they do not block at `mtx` - but their `flock(fd, LOCK_EX | LOCK_NB)` CAN conflict with the first object's SEPARATE fd.

CROSS-PROCESS CONTENTION IS NOT REQUIRED FOR THE BUSY PATH TO BE REACHABLE. This is the load-bearing conclusion. Two threads in one process, holding two cache objects, are enough. A reader who previously dismissed same-process contention as impossible on the grounds that `mtx` serialises it should discard that reasoning: `mtx` only serialises callers of the SAME object.

### 4. Why this is not a rare configuration: ONE CACHE OBJECT PER LOADED MODEL

Construction is in tools/server/server-context.cpp:

    prompt_cache->disk = std::make_unique<server_prompt_cache_disk>(disk_params)

inside `server_context::load_model()`, guarded by `cache_ram_mib != 0` and a non-empty `params_base.cache_disk_path`.

  - The object is REBUILT on every `load_model()`, INCLUDING WAKE.
  - Directory sharing is EXPLICIT: `disk_params.dir = params_base.cache_disk_path`.
  - The same file notes that REPLICAS ARE CHILDREN SHARING THE CACHE DIRECTORY.

COUNT: ONE PER LOADED server_context / MODEL DUPLICATE. It is NOT multiplied by `n_parallel` slots and NOT multiplied by `io_threads`. That bound is recorded because it is the figure a reader would otherwise overestimate - a deployment with many parallel slots does NOT proportionally increase the cache-object count, and therefore does not proportionally increase the number of distinct `mtx`/fd pairs.

### 5. The file itself documents that multiple cache objects per process are expected

`server_prompt_cache_disk` carries a STATIC SHARED TMP-ID REGISTRY with this comment:

    the tmp ids of this process, shared by every
    one of its cache objects. Two objects write the same prompt and a per-object counter would hand them the
    same tmp name.

The file is therefore not merely tolerant of several cache objects in one process - it is DESIGNED for it, and the shared registry exists precisely because two objects can be live at once and write the same prompt. Point 3 above is not an exotic path; it is the configuration the file already accounts for.

### 6. No same-thread self-contention exists

FOUR CALL SITES WERE CHECKED and none produces self-contention on the same thread:

  1. the dedup lock scope ENDS before `janitor()`;
  2. `janitor(false)` runs BEFORE the main lock scope;
  3. `dir_lock.release()` PRECEDES a later `janitor()`;
  4. `reclaim_suspects()` calls `janitor(false)` BEFORE the writer loop reaches the sweep.

So the blocking in point 3 is between DIFFERENT THREADS, never a thread waiting on a lock it already holds. That closes the self-deadlock reading of the original passage.

### 7. A separate latency effect, distinct from the skip question

`janitor()` and `write_job_to_disk()` pass `[&] { return !stopping; }` as the keep-waiting predicate. So a caller holding its object's `mtx` CAN SIT IN `acquire()`'S POLL LOOP - sleeps of 5, 10, 20, 40, 80 then 100 ms, CAPPED - for as long as contention persists and `stopping` is false.

Same-object callers then block at `mtx` behind it.

THIS IS HEAD-OF-LINE BLOCKING FOR SAME-OBJECT CALLERS, AND IT IS **NOT A FIXED-DURATION WAIT**. Recorded separately from points 1-6 because it answers a different question: the skip question is whether a caller reaches `try_lock()`, and this one is how long other callers wait once it does not. The poll schedule above matches the flat-100-ms ceiling described in 2026-12-27-file-lock-acquire-no-attempt-cap.md, but that record's subject is the absence of an attempt CAP; this is about wait DURATION under contention and is not covered by it.

## Net status of this correction

THE mtx OBSERVATION IS RESOLVED. The original observation was CORRECT about the mechanism and INCOMPLETE about its scope. THE BUSY PATH IS REACHABLE WITHIN ONE PROCESS, VIA SEPARATE CACHE OBJECTS.

Two things in the original passage are therefore superseded and must not be relied on:
  - the framing of the mutex behaviour as "contested territory and not a stable assumption to build on" - the mechanism is now settled;
  - any inference that the sweep's non-blocking intent is defeated only across processes. It is reachable within one process.

The original passage's own instruction - that if the investigation concludes, this record should be updated to point at the conclusion rather than restating the question - is what this section does. The passage above it is left intact so a reader can see what was believed and when.

- Why the status line at the top of this record is unchanged: this correction resolves an embedded QUESTION about contention reachability. It does not resolve the record's own DEFECT - `create_directories()` still fires per attempt and is still logged every time - so the record's subject remains DEFERRED - requires explicit user dispatch. Do not read this correction as closing the record.

## Dependant-sweep note

This correction is an instance of the dependant-sweep pattern: a pending fact was recorded as "under investigation" in durable text, and it has now gone stale. That pattern is covered by 2026-12-28-no-dependant-sweep-mechanism-for-corrected-premises.md.

THAT RECORD WAS NOT EDITED. Appending a fourth instance to it was not authorised in this segment, and the recorder did not audit it. The instance exists and is reported to the dispatcher for a decision.

Recorder's correction note (2026-12-28): appended to this file only. No other record was read for content, audited or edited. No product file was opened - every path and symbol above is transcribed from the supplied conclusion, not verified against source.