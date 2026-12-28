# common_file_lock::acquire() has no attempt cap and a flat 100 ms poll

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: common/file-lock.cpp, the `case status::busy:` branch
- Confidence: confirmed
- Observed evidence: Confirmed by reading. Sleeps a flat 100 ms between attempts, no initial short backoff, no attempt cap. Exits only on success, on status::error, or when keep_waiting returns false.
- Likely impact: Unbounded worst-case wait, roughly 50 ms expected added latency per contended acquisition. Affects server-service.cpp, common/hf-cache.cpp and common/download.cpp as well as the disk cache, all of which hold the lock for long periods.
- Why outside scope: The file is shared by four components and a tighter initial poll changes their CPU profile. Needs its own owner, review and test.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

NOTE ON SCOPE: the same-process double-hold in this file is a DIFFERENT defect from the one recorded here, and it has NO debt record by design. It is active authorized work being remediated in the originating task, not a deferred finding. Do not create a record for it. This record covers only the missing attempt cap and flat 100 ms poll.

## 2026-12-27 - Related pre-existing raciness observed during design work

close() concurrent with an in-progress acquire() on the same instance was never safe and is not made safe by the planned double-hold fix. A design lane reviewing common/file-lock.cpp observed this while analysing the hold-mutex design and explicitly did not attempt to fix it.

Confidence: suspected. The observation is that the two operations were never mutually excluded against each other; no reproduction exists.

Why outside scope: pre-existing, unrelated to the attempt-cap defect this record covers, and the lane that observed it correctly declined to expand its assignment.
