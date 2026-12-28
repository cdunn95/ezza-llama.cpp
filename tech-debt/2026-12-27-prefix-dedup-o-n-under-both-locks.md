# Prefix-dedup loop is O(N) prefix comparisons under both locks

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol write_job_to_disk(), the loop `for (auto it = entries.begin(); it != entries.end();)` calling `job_tokens.get_common_prefix(it->tokens)`, inside `std::lock_guard<std::mutex> lk(mutex);` and inside the directory lock, immediately before the rename
- Confidence: confirmed
- Observed evidence: Confirmed by reading.
- Likely impact: Rename latency grows with the entry count, on the critical path of every non-dedup write. A name-keyed index does not fix it; it would need a prefix structure.
- Why outside scope: Section 11 covers reconciliation, Section 12 covers eviction. Neither covers match search.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
