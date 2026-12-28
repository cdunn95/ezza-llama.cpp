# a suspect file persists indefinitely on a replica that never queues a write

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbols read(), mark_suspect(), janitor(), and the three janitor() call sites inside write_job_to_disk().
- Confidence: CONFIRMED by two lanes independently.
- Observed evidence: Transcribed verbatim from an independent read-only analysis.
  Observation: "In these three tests no write job is ever queued: the prompt misses, the state goes into the RAM cache, and with n_slots=1, n_ctx=512 and the default cache_ram nothing is evicted, so save() is never called and the writer never runs. The suspect-reclaim path is therefore dead code for these tests."
  Sharp edge: "if any of these tests were changed to corrupt the file after the server had already indexed it - for example by corrupting during a live session and then re-prompting - the new behaviour would mark it suspect, leave it on disk, and assert files[0] not in cache_files() would fail, because with no queued write there is no janitor pass to reclaim it."
  Corroborating disclosure from the implementing engineer: "A replica that is write-idle performs no janitor passes, so a file it has marked suspect persists indefinitely on that replica. Reclamation is writer-driven by design (option iv); fixing this needs a trigger on the read path, which is exactly what option (c) was prohibited for."
- Likely impact: Disk occupied by files that will never be reclaimed on a write-idle replica. Not a correctness failure - the file is skipped by find() and never served - but the space is not returned.
- Why outside scope: This is the disclosed cost of the approved suspect-marking design. The alternative, taking a directory lock on the read path, was explicitly prohibited because it activates a budget double-hold at io_threads = 1. Recorded as an accepted design consequence rather than a defect, so a future reader does not mistake it for an oversight.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
