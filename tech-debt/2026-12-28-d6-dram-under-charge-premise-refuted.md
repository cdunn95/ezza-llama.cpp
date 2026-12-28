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
