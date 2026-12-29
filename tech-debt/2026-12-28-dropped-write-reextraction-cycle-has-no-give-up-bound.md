# A dropped persistent-KV write triggers an unbounded re-extraction cycle, throttled but never terminated

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An independent senior trace of the persistent-KV write-failure path, 2026-12-28. A precise task identifier was not supplied to the recorder and is marked UNKNOWN. Not being fixed in scope.
- Affected path / symbol: tools/server/server-cache-disk.cpp (invokes the `write_dropped` callback at the final-failure sites) and tools/server/server-context.cpp (callback registration around line 1326-1340, the capturing lambda around line 1140-1146, the consumer around lines 1402-1412, and the re-extraction around lines 1428-1455).
  LINE NUMBERS ARE POINT-IN-TIME AND UNRELIABLE. tools/server/server-cache-disk.cpp and server-context.cpp have been edited by other engineers during this workstream, and a senior agent was reading server-cache-disk.cpp when this was recorded. The mechanism, not the line numbers, is the durable part. The recorder opened neither file.
- Confidence: CONFIRMED by an independent senior trace. The recorder did not open any source file and re-derived nothing.
- Observed evidence: Transcribed as supplied.

  MECHANISM:
  1. A write is finally dropped and pushes its hash onto `sweep_drops`.
  2. The next sweep erases every `sweep_sigs` entry matching that hash.
  3. `prompt_save()` creates a fresh job and installs the signature again.
  4. The fresh job gets `n_attempts = 0`; the one-retry limit does NOT carry across sweeps.
  5. If the write is dropped again, the cycle repeats.

  THE 5000 ms SWEEP CHECK IS A THROTTLE, NOT TERMINATION.

- Likely impact: Under persistent write failure the re-extraction cycle repeats indefinitely. The work is paid in full on every prompt, for as long as the failure persists, with the sweep interval as the only thing bounding the rate.

## There is no give-up bound, and that is the defect

Nothing in this cycle terminates it. No bounded retry count survives the sweep, because the fresh job starts at `n_attempts = 0` by construction. No escalating backoff, no permanently-suspect state, no give-up policy. The cycle is open-ended by design of the pieces, not by a single missing check.

## What came back CLEAN, recorded because it closes questions

Two things were verified while tracing this and BOTH came back clean. They are recorded so that nobody re-opens them.

  - The callback captures its `deps` struct BY VALUE, holding pointers to context members (`sweep_drop_mutex`, `sweep_drops`). Those members are declared BEFORE `prompt_cache`, so reverse destruction destroys the cache first. `flush_prompt_cache()` also drains the writer queue. NO DANGLING CAPTURE.
  - `n_writes_dropped` is increment-and-report only. server-context.cpp:3872 includes `get_stats()` in metrics output. NO server-context branch reads it to gate recovery. So the separately-recorded double-count affects only the reported statistic, NOT consumer behaviour.

The second point bounds a known defect elsewhere: 2026-12-28-n-writes-dropped-double-counts-a-retried-job.md records that the counter can be incremented more than once for a single dropped job. That defect is real but it does NOT affect this cycle's behaviour, because nothing consumes the counter to make a recovery decision. Do not read this record as making that record wrong, and do not read the clean result here as covering it.

## Reachable causes after the tmp-identity fix

Persistent I/O errors, disk-full / write / fsync failures, min-free rejection, directory-lock failure, and rename failure.

These are logged with DIFFERENT REASONS inside `write_job_to_disk()`, but the callback receives ONLY THE HASH, and the counter AGGREGATES them. So an operator reading metrics sees one number for five distinct causes and must go to the per-write log lines to tell them apart.

Pre-queue quota rejections in `save()` do NOT invoke `write_dropped()`. That exclusion is deliberate and is recorded so the boundary of this defect is not over-read: a quota rejection is not a dropped write and does not start this cycle.

## Why this matters NOW rather than later

Before the tmp-identity fix, EVERY write failed, so this loop WAS the production symptom: the tier never filled and the work was paid in full on every prompt.

The fix makes writes succeed, so the path becomes RARE and therefore UNTESTED, at exactly the moment it becomes LOAD-BEARING AGAIN. That is the shape worth remembering: a latent path is exposed by the fix that unblocks it, and it has no field history because it has never run under working conditions. The same shape produced 2026-12-28-dedup-path-does-not-advance-entry-recency.md, recorded the same day, where the identity fix made a never-executed dedup path reachable.

- Why outside scope: It is not one of the authorized work items, and the GIVE-UP POLICY - bounded retries, escalating backoff, or a permanently-suspect state - is A DESIGN DECISION RESERVED TO THE OWNER, not a mechanical repair. Choosing among those three shapes changes failure behaviour under disk pressure, which is not a recorder's call.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Not to be done from this record

- Do not add a retry bound, backoff or suspect state on the strength of this record. The policy is the owner's decision and no shape is recommended here.
- Do not re-open the dangling-capture question or the `n_writes_dropped` gating question. Both came back clean, above.
- Do not treat the 5000 ms sweep check as protection. It bounds the RATE, not the repetition.
- Do not read the clean `deps` result as covering other callbacks; it covers this one.

Recorder's dedup note (2026-12-28, recording segment): checked this directory before creating this file. Searches covered `write_dropped`, `sweep_drops`, `sweep_sigs`, "re-extraction", `reextract`, "give up", "attempt limit", `n_attempts`, `prompt_save`, `sweep_orphan_tmps`, "dropped write", "write failure", "never filled", "paid in full", "prompt cache disk", `signature` and `tmp-identity`, plus a sweep for any record mentioning a callback in a drop or sweep context.

`write_dropped`, `sweep_drops`, `sweep_sigs`, `reextract`, "give up", "attempt limit", `n_attempts`, `prompt_save`, "dropped write", "write failure", "never filled", "paid in full", "prompt cache disk", `flush_prompt_cache` and the callback sweep ALL returned ZERO hits. NO existing record covers this defect. A new file was created rather than an append.

The two terms that did hit, both read and both rejected:
  - "re-extraction" hits 2026-12-28-dedup-path-does-not-advance-entry-recency.md, in the DERIVED note that re-extraction produces a fresh commit with a new `t_used`. That record is about the dedup path failing to ADVANCE recency; this one is about a DROPPED write restarting the cycle with no bound. Both mention re-extraction as a consequence, from opposite directions. Neither covers the other.
  - `sweep_orphan_tmps` hits 2026-12-28-stale-serial-tmp-test-may-pass-on-timing.md, which names it as the sole reclamation path and states the 60-second cadence is designed behaviour. Different function, and that record explicitly does not claim sweep_orphan_tmps is defective.

No fix beyond the policy shapes named above is proposed, implied or admissible from this record.