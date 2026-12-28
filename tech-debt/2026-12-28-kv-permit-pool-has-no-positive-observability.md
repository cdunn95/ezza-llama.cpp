# the KV permit pool emits no positive log line, so a zero-slot bail out is invisible

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: read-only check of the live log service after a deployment, 2026-12-28 between 08:19 and 08:24. The exact task identifier for that session was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: tools/server/server-kv-permit.cpp, permit pool initialization and permit acquisition. No file:line was supplied; the component is named only.
- Confidence: CONFIRMED that no permit-pool line is emitted at the observed verbosity. SUSPECTED that this is an observability gap rather than a functional defect.
- Observed evidence: Transcribed as supplied by the checking session. The recorder did not re-derive it and made no network request.
  Seven fetches totalling roughly 100 KB, about 700 line-instances, retrieved over 5.5 minutes on 2026-12-28 between 08:19 and 08:24 from the deployment log service. The service address is withheld from this record; the recorder judged an internal endpoint address to be sensitive data and not diagnostic content.
  An exhaustive case-insensitive search for "permit", "acquire", "semaphore", "budget", "n_slots_", "slot_pool" and "kv_pool" returned ZERO hits. The only "pool" hit in the retrieved window was an unrelated llama threadpool init line.
  The concern this creates: a known silent degradation mode exists in which permit pool initialization bails out to a zero slot count and permit acquisition then degrades to a no-op, after which the logs look healthy. Absence of errors therefore proves nothing about the pool.
  Adjacent but NOT equivalent evidence: "load_model: initializing, n_slots = 1" appeared for two replicas, and "--parallel 1" appeared in an argument dump. The checking session could not confirm that the n_slots printed by load_model is the same variable the permit path reads, so this is corroborating only and must not be read as confirmation.
- Likely impact: a permit pool failure in production would be invisible, and the resulting unbounded concurrency would defeat the cache-sharing safety work.
- Why outside scope: it is an observability gap, not a defect in the change set being built, and adding logging was not requested.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): the two records the dispatcher pointed at were checked first. 2026-12-28-t-load-metric-change-unobserved.md covers a test-coverage gap for the t_load metric and says nothing about permit-pool logging; 2026-12-27-kv-permit-possible-one-fd-reuse.md covers a suspected one-fd-reused critical-section shape; 2026-12-27-pid-alive-fails-open-non-linux.md covers a non-Linux liveness branch that fails open. None of the three covers the absence of a positive permit-pool log line, so a new file was created rather than an append.
