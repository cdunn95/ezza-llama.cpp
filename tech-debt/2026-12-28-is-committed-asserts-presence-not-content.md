# is_committed() asserts presence without verifying content

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - the recorder was not supplied with a task identifier or scope statement for this finding. It was reported by an engineer working an active implementation segment on 2026-12-28. Where the supplied text names a neighbouring scope, that context is carried below rather than invented here.
  The supplied scope context is that this is not a defect today and no named requirement depends on it.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol `is_committed()`.
- Confidence: CONFIRMED by reading, as supplied. Currently LATENT - there is no production caller today. The recorder did not open the file in this segment.
- Observed evidence: Transcribed as supplied.
  It returns true on `e.name == name && !e.suspect && e.validated`. No CRC, no identity recheck, no content component.
  There is no production caller today - only tests, the definition and one log string.
- Likely impact: A future consumer that trusted `is_committed()` instead of reading would inherit exactly the stale-content assertion the source record warns about. No present-day impact, since nothing in production calls it.
- Why outside scope: Not a defect today, and no named requirement depends on it.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on `is_committed()`. Searches covered is_committed, "presence not content", and validated. Two existing records mention the symbol and neither is this finding, which is why this is a new file rather than an append:
  - 2026-12-28-is-committed-depends-on-post-rename-stat.md records that `validated` DEPENDS ON stat() succeeding after a commit, so `is_committed()` can return FALSE for a committed file. That is a FALSE-NEGATIVE direction, and its mechanism is the dependency of the validated flag on a post-rename stat().
  - 2026-12-28-cache-disk-load-cannot-distinguish-stale-index-from-missing-file.md mentions the symbol while describing load-time diagnostics.
  This record is the opposite direction - the predicate verifies no content at all, so it could return TRUE for stale content - and its mechanism is the absence of any content component. The two are complementary, not duplicative: one says the flag can be spuriously false, the other says nothing makes it robustly true. A new file was created rather than an append.

Relationship to the wider dedup-gate question: the supplied evidence for N9 in this segment states that the CRC backstop prevents serving corrupt state on every read path, so the latent risk here is about a FUTURE consumer bypassing that validation, not about the current read paths.