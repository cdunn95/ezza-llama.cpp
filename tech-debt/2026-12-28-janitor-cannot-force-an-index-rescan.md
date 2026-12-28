# the janitor cannot be used to force an index rescan: it returns early when there is nothing to reclaim

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol janitor(), the early return at line 1317. Related: janitor() is one of the few places that calls refresh(), and the reliable forced-refresh alternative runs through save(), flush() and writer_loop() at line 1850.
- Confidence: CONFIRMED as to the mechanism, by reading. Not executed. Supplied by an agent that traced the code; the recorder did not open the file.
- Observed evidence: Transcribed verbatim.
  The mechanism: "janitor() - NOT forced. Line 1317: if (victims_evict.empty() && victims_ttl.empty() && victims_suspect.empty()) { return; }. It refreshes only when it has something to reclaim."
  Why it matters, as supplied: janitor() is one of the few places that calls refresh(), so an attempt to use it as a reliable way to force an index rescan silently does nothing when there is nothing to reclaim.
  The reliable alternative, verbatim: "save() + flush() reaching writer_loop():1850 IS [a forced refresh] - flush() waits for jobs_pending.empty() && n_writing == 0, ~~which cannot become true unless a writer took a batch~~ ANNOTATED 2026-12-28: QUESTIONABLE, not confirmed. See "Pointer, added 2026-12-28" at the end of this file., and taking a batch always falls through to line 1850."
- Likely impact: Anyone writing a test or a diagnostic that intends to force an index rescan via the janitor will get a silent no-op in the common case where the cache is under its limit and nothing is suspect or expired. The test then passes or fails for reasons unrelated to the rescan. This already caused one regression test to be abandoned as unwritable, although the actual reason it was unwritable was a different defect that is being fixed separately.
- Why outside scope: Changing janitor()'s early return, or adding a public rescan entry point, is a production change that was not requested.
  General: This is an incidental finding surfaced during the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
- Concurrency note, so this record is not misread: two engineers are editing tools/server/server-cache-disk.cpp and tests/test-server-component.cpp right now. The recorder did NOT open either file. The line numbers 1317 and 1850 are transcribed as supplied and may already have shifted; treat them as point-in-time pointers, not current facts. The mechanism statement, not the line numbers, is what was confirmed.

Recorder's dedup note (2026-12-28, recording segment): checked every existing record in this directory before creating this file. The keyword sweep covered: janitor, victims_evict, victims_ttl, victims_suspect, "early return", "force", "forced refresh", "force.*rescan", refresh, rescan, "test entry point", "public entry point".

The nearest record is 2026-12-28-janitor-has-no-public-entry-point-for-tests.md, and it does NOT cover this issue, so this is a separate record rather than an append. That record is about VISIBILITY and test access: the janitor is private, has no public run_janitor() or test hook, its two passes cannot be isolated, and its internals are not observable. None of its four points concerns the early return. The two issues are distinct in both mechanism and remedy - that one would be addressed by exposing the janitor or adding a test seam, this one by changing or conditioning the early return, or by adding a public rescan entry point. A public janitor would still not force a rescan while the early return stands, so the existing record does not imply this one away. Both records cross-reference the other so neither is read as the whole story.

The remaining janitor-adjacent records are different symptoms: 2026-12-28-suspect-file-persists-when-no-write-is-queued.md (a write-idle replica never reclaims a suspect file), 2026-12-27-jobs-pending-size-priced-before-tmp-exists.md (the occupied-size computation), 2026-12-27-tmp-name-parse-duplicated.md (duplicated filename parsing), and 2026-12-28-suspect-flag-comment-imprecise.md (a comment's wording).

Forced refresh and directory-mtime invisibility are separately recorded in 2026-12-28-stale-skip-residual-cases.md, which is the record for the refresh_if_dir_changed() scheme. A new file was created rather than an append.

## Pointer, added 2026-12-28

- Date: 2026-12-28
- Status: POINTER ONLY. This record's subject, the janitor early return, is untouched, and its status remains DEFERRED - requires explicit user dispatch.
- Originating task: the contradiction sweep run alongside the correction of three other records in this directory, one of which concerns n_writing and flush().
- What was checked: whether the flush() predicate quoted at line 11 above contradicts anything established by that correction.
- Observation, QUESTIONABLE and NOT CONFIRMED: the quoted clause "which cannot become true unless a writer took a batch" looks doubtful. At the pinned snapshot c029cf0d11a595c280a3f62afd1f07e6b1407574, n_writing is declared `std::atomic<int> n_writing = 0;` at tools/server/server-cache-disk.h:301, and jobs_pending starts empty. At rest, with no writer active and nothing queued, both halves of `jobs_pending.empty() && n_writing == 0` are already satisfied, so flush() would return immediately without any writer having taken a batch. If that reading holds, the predicate is satisfiable at rest and the quoted reasoning is wrong. The record's actual subject, that janitor() returns early and so does not force a rescan, is unaffected either way.
- Confidence: reading-based only. NOT executed, no build, no test. Marked QUESTIONABLE deliberately; it is not a refutation, and no upgrade to confirmed is claimed.
- Relationship to the correction: 2026-12-28-n-writing-increment-outside-loop-flush-suspected.md has been annotated to record that the n_writing counter balances on every traced path. That correction is about the counter. This pointer is about the predicate's satisfiability at rest. They are related but distinct, and this pointer does not depend on the correction being right.
- Why no change was made: the record's subject and conclusions are not affected, and settling the predicate question would mean investigating code another engineer is concurrently editing. It was left alone and is reported as an observation only.
