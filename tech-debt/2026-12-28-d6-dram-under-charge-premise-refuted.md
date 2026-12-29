# D6: "staging claims under-charge DRAM" - premise REFUTED, mechanism present, no change made

- Date: 2026-12-28
- Status: D6: CLOSED - premise refuted, no change authorized
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. D6 was carried on a widely-quoted defect list as "staging claims under-charge DRAM". It has been investigated and the premise is refuted. This record exists so a future reader of this checkout does not treat D6 as an open defect and does not re-investigate it.
- Affected path / symbol: tools/server/server-cache-disk.cpp - the write-queue budget claim and its release. Symbols named by the investigating engineer: size_file(), write_job_to_disk(write_job &), the per-job release in the writer loop, jobs.clear(), jobs.swap(jobs_pending), WRITER_SLICE_MAX. Related files cited: server-kv-budget.h (stated cap semantics), common/common.h:1427 (common_state_data as std::vector<uint8_t>), server-cache-disk.h.
  ALL LINE NUMBERS CITED ANYWHERE IN THIS RECORD ARE POINT-IN-TIME AND UNRELIABLE. They were read from a working tree that other engineers were actively editing, including this same file. Do not treat any of them as current.
  The recorder did not open tools/server/server-cache-disk.cpp. Everything below is transcribed from the investigating engineer's report and is attributed to them.
- Confidence: HIGH on the price question, exactly as the investigating engineer stated it: "CONFIDENCE: high. The claim prices retained DRAM faithfully."
  CRITICAL LIMIT ON THAT CONFIDENCE. It was established by READING CODE. Nothing was built, nothing was run, nothing was measured. This is NOT verified-by-execution and NOT runtime-observed, and it must not be upgraded to either on a later reading. There is NO test coverage for this claim. Stated plainly: it is not test-covered.

## The three claims that have been attached to D6, and which one is true

Record all three, because all three have appeared in discussion. Only the middle one is true.

1. ~~"cannot be determined"~~ WITHDRAWN. It was a placeholder carried before the investigation ran. Do not treat it as a live position.
2. "Mechanism present, premise refuted, no change made." TRUE. This is the disposition of record.
3. ~~"fixed"~~ NOT CLAIMED, and deliberately so. Nothing was changed and nothing needed to be. Anyone upgrading this record to "fixed" is misrepresenting it: there was no defect in the price, therefore no fix.

## Observed evidence (supplied verbatim by the investigating engineer)

  "Mechanism survives. Baseline 5e6b4846d9: release at :1264, jobs.clear() at :1321,
   jobs.swap(jobs_pending) at :1221 taking the whole queue. Current: release per job at :1883,
   jobs.clear() at :1964, bounded slice capped at WRITER_SLICE_MAX = 8 (:1834).
   write_job_to_disk(write_job &) only READS the buffers - no move, clear, swap or reset - so
   nothing is freed early. At the tail of a batch all 8 claims are released while all 8 jobs are
   still resident.

   a5368443e4 PARTIALLY MITIGATED it: the over-charge window shrank from 'the whole queue, up to
   ram_budget' to 'one slice of at most 8 jobs'. It did not fix it.

   THE PRICE IS NOT AN UNDER-CHARGE. size_file = sizeof(header) + size_tokens + size_main +
   size_drft + size_checkpoints (:810), and the job retains exactly those buffers: tokens_data,
   main, drft, and the checkpoint payloads. common_state_data is std::vector<uint8_t>
   (common/common.h:1427), so ->size() is the exact byte count. Residual deltas are +40 B per
   checkpoint (server_cache_disk_checkpoint, a disk header not retained in RAM - an overcharge)
   versus ~100-200 B per checkpoint for the in-RAM object plus list node (an undercharge). They
   partially cancel and are noise against MiB granularity plus the per-job MiB ceiling round-up,
   which is also an overcharge. CONFIDENCE: high. The claim prices retained DRAM faithfully.

   THE TIMING GAP IS REAL BUT IS THE DOCUMENTED SEMANTICS. server-kv-budget.h: 'bounds the total
   bytes held in DRAM by the write queues, released once each job has been written to disk'.
   Line :1883 implements precisely that. The residual window is microseconds on the normal path;
   on the retry path it includes a blocking flock per retried job (:1897-1899 documents this).
   Moving the release past jobs.clear() would change when the cap is relieved - CACHE-BUDGET
   SEMANTICS, EXPLICITLY PROHIBITED.

   Did I edit anything for D6? No."

Notes on the evidence above, recorded so it is not misread later:

- "Mechanism survives" refers to the release-timing window: a claim is released before the job it
  accounted for has been fully released from memory. That window exists. It is not a
  mis-accounting of the bytes.
- The two residual deltas (+40 B per checkpoint overcharge, ~100-200 B per checkpoint
  undercharge) partially cancel and are noise against MiB granularity. They are not a defect and
  are not worth a change on their own.
- The timing gap is the documented contract, not a violation of it. The owner has prohibited
  changing when the cap is relieved.

## Likely impact

Low as a product defect: none, on the evidence supplied. The real risk is downstream of the
record, not in the code:

1. A future reader of the defect list treats D6 as an open defect and spends time re-investigating
   a question already answered, or "fixes" something that was never broken.
2. Worse, the only change that would close the residual timing window is moving the claim release
   past jobs.clear(). That changes when the DRAM cap is relieved, i.e. it changes cache-budget
   semantics, which the owner has explicitly prohibited. A reader who does not know the premise was
   refuted may propose or attempt exactly that.
3. Anyone quoting "D6: staging claims under-charge DRAM" without this record propagates a false
   statement about the code.

POINTER 2026-12-28: the "Low as a product defect: none" line at the top of this section is scoped to the PRICE question only, and it is NOT a measure of exposure. Read ADDENDUM 2026-12-28, section C1 below, BEFORE sizing the exposure: it establishes the residency window structurally at (n - i - 1) * T per job, averaging (n-1)/2 jobs per writer thread with n bounded by WRITER_SLICE_MAX = 8, which is 3.5 jobs' worth at a full slice. A reader who stops at "none" will size the exposure wrong. The CLOSED disposition and the prohibitions on moving the claim release, changing the cap and changing the pricing all STAND unchanged, and the pricing analysis is NOT reopened by this pointer.

## Why this is recorded rather than fixed

The disposition is "no change, and no change authorized". It is NOT "deferred pending fix", and it
must not be re-labelled as such.

- There is no price error to fix: the claim prices retained DRAM faithfully.
- The only remaining change would move the claim release past jobs.clear(), which alters
  cache-budget semantics. That is explicitly prohibited by the owner.
- Therefore there is no authorized follow-up work attached to D6, and none should be dispatched
  from this record.

## Why this is a separate record

Recorder's dedup note (2026-12-28, recording segment). Before creating this file the recorder
searched tech-debt/ for an existing record covering D4, D6, notify_all, cv predicate, writer wake,
idle gate, idle_seconds, budget claim release, DRAM under-charge, staging claims, or the D1-D9
defect list. Case-insensitive sweeps over all 50 records returned no match for: notify_all, cv
predicate, writer wake, idle gate, idle_seconds, under-charge, undercharge, staging claim, claim
release, D4, D6, D1-D9, WRITER_SLICE_MAX, defer_if_handoff, jobs.clear.

No existing record covers this defect or its disposition, so nothing was appended to an existing
file. The nearest neighbours, all different symptoms, are:

- 2026-12-27-jobs-pending-size-priced-before-tmp-exists.md - a DISK occupancy overstatement in
  janitor(), conservative direction, still deferred. Different quantity, different direction,
  different file region.
- 2026-12-27-budget-double-hold-precondition-unverified.md - budget double-hold reachability, not
  claim pricing.
- 2026-12-27-n-evictions-residual-inaccuracies.md - eviction count accuracy.

None of them asserts or implies anything about the DRAM price of a staging claim, so this record
does not duplicate them.

## ADDENDUM 2026-12-28 - disposition STANDS; one separate defect noted, not merged

Appended by a recordkeeping session on 2026-12-28. No product file, test, build, test run or git operation was performed for this addendum. The recorder did not open any source file in this segment; everything below is transcribed as supplied. Nothing above was deleted or reworded, and the Status line is UNCHANGED.

- The premise remains REFUTED.
- The disposition "CLOSED - premise refuted, no change authorized" STANDS.
- DO NOT RESURRECT THE PRICING REDESIGN. Everything this record argues against still argues against itself.

Recorded here only so the two are not conflated later: a SEPARATE defect exists in the same area, is INDEPENDENTLY EXECUTION-CONFIRMED, and is NOT the same thing as D6.

- What it is: a completed job's memory remained RESIDENT while its budget claim had already been RELEASED, and another job in the same batch was BLOCKED.
- The bug, stated as supplied: releasing a budget claim does not release the BUFFER. The accounting says the memory is gone; the process still holds it.
- That defect is being worked SEPARATELY and must not be conflated with the refuted pricing premise.

Why this addendum does not reopen or amend D6: the D6 question is whether the claim PRICES retained DRAM faithfully, and this record answers that it does. The separate defect is about the claim's release not being accompanied by a buffer release. Different question, different object. The refutation above is untouched by it, and the prohibition on moving the claim release past `jobs.clear()` still stands.

## ADDENDUM 2026-12-28 - two corrections from the staging-memory investigation. CLOSED status UNCHANGED, pricing UNCHANGED.

Appended by a recordkeeping session on 2026-12-28. No product file, test, build, test run or git write of any kind was performed for this addendum. The recorder did not open any source file in this segment; everything below is transcribed as supplied. Nothing above was deleted, reworded, struck or reordered, and the Status line is UNCHANGED.

WHAT THIS DOES NOT DO. It does NOT reopen the pricing analysis, the cap, or the claim-release point. The premise remains REFUTED and "CLOSED - premise refuted, no change authorized" STANDS. The prohibition on moving the claim release past jobs.clear() stands unchanged. Neither correction below authorises any product change.

### C1. The "microseconds" figure is TRUE ONLY FOR THE LAST JOB IN A SLICE

The quoted evidence above states: "The residual window is microseconds on the normal path."

That sentence is TRUE ONLY FOR THE LAST JOB IN A SLICE. Read literally it understates the window by orders of magnitude.

The investigating engineer established the window STRUCTURALLY:
  - For job i in an n-job slice where each write takes time T, the budget claim is released at (i+1)*T.
  - The buffers are not freed until n*T, when jobs.clear() runs at the very end of the iteration.
  - So unaccounted residency for that job is (n - i - 1) * T.
  - Averaged over the slice that is (n-1)/2 jobs' worth per writer thread, with n bounded by WRITER_SLICE_MAX = 8.
  - At a full slice that is 3.5 jobs' worth.

The worst case, stated concretely: for job 0 of 8, the window is SEVEN further full disk writes - tmp create, fwrite of header plus tokens plus main plus drft plus checkpoints, fsync, rename, prefix removals, directory fsync. That is NOT microseconds.

WHY THIS CORRECTION MATTERS, and it is the reason it is recorded rather than left implicit: a reader who takes "microseconds" literally will underestimate the window by orders of magnitude and deprioritise a real exposure. The arithmetic above is the correction to the DURATION of the residency window. It is not a correction to the PRICE. The claim still prices retained DRAM faithfully, and that conclusion is unaffected.

Note the relationship to the addendum immediately above this one: that addendum records the residency defect as separately worked. C1 sizes its duration. It does not change what the defect is, and it does not make D6 open.

### C2. The observed "blocked job" is NOT caused by resident memory

The evidence transcribed above describes two things recorded together: a completed job's memory remaining RESIDENT while its budget claim had already been released, AND another job in the same batch being BLOCKED. Recording them together implies a causal link.

THE INVESTIGATION TRACED EVERY WAIT IN THE BATCH PATH AND FOUND NONE THAT WAITS ON RESIDENT STAGING MEMORY:
  - Global budget (server_kv_budget::try_acquire): NEVER BLOCKS. The header states "An exhausted cap fails at once ... it never waits for room"; the caller drops the job.
  - Per-process ram_budget: NEVER BLOCKS; drops.
  - Permit pool from the writer loop: NON-BLOCKING. Returns false, the loop breaks, and the remainder is DEFERRED, not blocked.
  - Permit pool from the handoff: BLOCKS, but is not caused by residency.
  - The writer thread itself: jobs in a slice are strictly sequential on one thread. Inherent, not residency-driven.

THE ONLY REAL BLOCK INSIDE A BATCH IS THE DIRECTORY LOCK (<dir>/.lock). It is shared with every other replica and with janitor(), which acquires it with a WAITING predicate and holds it across a full refresh plus all victim removals. Note that janitor() is itself invoked from the dedup-skip path of write_job_to_disk, so one dedup-skipping write can hold the lock while another writer thread's job blocks on it. That is the most plausible reading of "another job in the same batch was blocked".

THE REFUSAL TO INVENT A CAUSE, recorded because it is the important methodological point: the investigating engineer explicitly REFUSED to invent a causal link, and stated: "the honest report is that these are two phenomena observed together, not one cause." That refusal is part of the finding. A future reader should preserve the separation rather than tidy it into a story.

ONE INDIRECT MECHANISM, NAMED BY THE ENGINEER AS A HYPOTHESIS AND NOT A FINDING, and labelled the same way here: if the process or cgroup is near its memory limit, holding several extra snapshots can push the kernel into reclaim, which slows the next fwrite and lengthens the batch. NO EVIDENCE. NOT TESTED. Do not read this as a mechanism that has been established.

Relationship to the addendum above: that addendum recorded the two phenomena together and called the defect independently execution-confirmed. C2 does NOT retract that. It corrects the INFERENCE that the blocked job was caused by the residency. The residency defect stands on its own evidence; the causal link to the blocked job does not.
