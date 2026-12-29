# janitor() re-runs a full refresh() mid-pass, doing two victim-collection passes plus a full rescan per run

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - the recorder was not supplied with a task identifier or scope statement for this finding. It was reported by an engineer working an active implementation segment on 2026-12-28. Where the supplied text names a neighbouring scope, that context is carried below rather than invented here.
  The supplied scope context is that this is a different function from the one scoped for study, and that fixing it is a separate design decision.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol `janitor()`.
- Confidence: CONFIRMED by reading, as supplied. Impact NOT measured. The recorder did not open the file in this segment.
- Observed evidence: Transcribed as supplied.
  `janitor()` collects victims, takes the directory lock, then calls `refresh()` and recomputes everything from scratch. That is two victim-collection passes plus a full rescan per janitor run.
- Likely impact: Redundant work on the eviction path, in the same family as the reconciliation cost already studied. The magnitude is NOT measured and is not claimed here.
- Why outside scope: It is a different function from the one scoped for study, and fixing it is a separate design decision.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on janitor() internals. Searches covered janitor(), refresh() mid-pass, "recompute", and redundant work. No existing record covers the duplicated victim collection or the mid-pass rescan. The nearest matches are different janitor() symptoms. 2026-12-28-janitor-cannot-force-an-index-rescan.md is about the early return at line 1317 making janitor() a silent no-op when there is nothing to reclaim, which is a testability and diagnostic-reliability concern; it does not describe the two-pass structure or the mid-pass refresh(). 2026-12-28-janitor-has-no-public-entry-point-for-tests.md is about test access to the janitor. 2026-12-28-conditional-refresh-rejected-read-path-invisibility.md concerns making refresh() calls conditional on the read path and was rejected by its own author. A new file was created rather than an append.

Relationship to N11: the reconciliation cost inside refresh() that this rescan invokes is analysed separately in 2026-12-28-refresh-local-index-design-available-option.md. That record is about the cost WITHIN refresh(), not about janitor() calling it twice.