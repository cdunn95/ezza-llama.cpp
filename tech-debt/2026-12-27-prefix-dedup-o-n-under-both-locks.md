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

## ADDENDUM 2026-12-28 - premise correction

Appended by a recordkeeping session on 2026-12-28. No product file, test, build, test run or git operation was performed for this addendum. The recorder did not open any source file in this segment; everything below is transcribed as supplied. Nothing above was deleted or reworded, and the Status line is unchanged.

The "linear prefix comparison" premise in the title and body above DOES NOT MATCH the baseline implementation.

- In `tools/server/server-common.cpp`, `get_common_prefix()` is TWO-STAGE: a binary search over chained SHA-256 block hashes produced by `get_common_prefix_lower()`, then a token loop HARD-BOUNDED to fewer than 64 iterations, because `max_idx - min_idx = min_size mod 64`.
- Consequence: a 100k-token prompt costs the same tail work as a 1k-token one.
- The per-entry cost is therefore O(log n_blocks) hash compares plus at most 63 integer compares, NOT O(n_tokens). The title's "O(N)" does not hold for the prefix-comparison term.

Correction to the lock attribution as well:
- The dedup call site is on the BACKGROUND WRITER THREAD, under the directory lock AND the cache mutex. That is what "both locks" refers to, and that part of the title is correct.
- `find()` holds the cache mutex ONLY and never the directory lock.
- The directory lock is taken only in `write_job_to_disk()`, `janitor()` and the removal paths.

Both files were clean against HEAD, so this correction does not rest on in-flight work.

Net effect on this record: the mechanism named in the title is not the cost that exists. What remains standing is the two-lock attribution and the observation that a name-keyed index does not fix match search. The complexity claim above should not be relied on.
