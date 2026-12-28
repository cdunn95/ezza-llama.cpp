# disk prompt cache observed at 92 to 94 percent of its limit with no observed eviction

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: read-only check of the live log service after a deployment, 2026-12-28. The exact task identifier for that session was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: the disk prompt cache at /kv-cache/, which is the on-disk store managed by tools/server/server-cache-disk.cpp. The recorder did not map the log line to a specific symbol.
- Confidence: CONFIRMED as measured. SUSPECTED as an operational risk.
- Observed evidence: Transcribed verbatim from the log, as supplied. The recorder did not re-derive it.
  "disk prompt cache '/kv-cache/': 38 prompts, 17 files of other models, 60589.920 MiB (limit: 65536.000 MiB)"
  "disk prompt cache '/kv-cache/': 9 prompts, 47 files of other models, 61315.090 MiB (limit: 65536.000 MiB)"
  That is 92 to 94 percent of the limit. Zero hits for "evict", "dedup" or "suspect" anywhere in the retrieved window.
  IMPORTANT QUALIFIER, recorded explicitly at the dispatcher's instruction: the log verbosity observed was 3, and this codebase emits new diagnostics at debug level, which requires a higher level. Missing lines are therefore NOT evidence that eviction is not happening. The zero-hit result for "evict" carries no weight about behaviour; only the occupancy figures are measured facts.
- Likely impact: a cache at 92 percent of limit with unobserved eviction behaviour could thrash or reject writes under load.
- Why outside scope: it is a deployment capacity observation, not a defect in the change set.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked the nearest existing records and reused none of them. 2026-12-28-p5-shadows-queue-overflow-eviction-in-cap-tight-configs.md is about the queue-overflow eviction loop being shadowed by the budget claim inside the test suite; 2026-12-27-n-evictions-residual-inaccuracies.md is about counter accuracy. Neither covers measured production occupancy against the cache limit, so a new file was created rather than an append.
