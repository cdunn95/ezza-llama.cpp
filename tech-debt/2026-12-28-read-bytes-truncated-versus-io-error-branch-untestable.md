# The correctness-only truncated-versus-io split in read_bytes() is not reachable from any test

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An active implementation segment in this repository, reported 2026-12-28 by an engineer working that segment. The exact task identifier for that segment was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: tools/server/server-cache-disk.cpp, the truncated-versus-io split inside read_bytes().
- Confidence: CONFIRMED, as supplied. The recorder did not open the file in this segment.
- Observed evidence: Transcribed as supplied. There is no fault-injection seam for injecting an I/O error into fread, so the branch that distinguishes a genuine short read from an operational failure cannot be exercised. The branch is correctness-only and will ship untested. Adding a seam is blocked because debt record #30 forbids a public testing entry point, which resolves to tech-debt/2026-12-28-janitor-has-no-public-entry-point-for-tests.md.
- Likely impact: The single most dangerous defect class in this area - an operational error being mistaken for corruption - is fixed on a branch that no test can reach.
- Why outside scope: The seam is explicitly excluded by an existing record. Adding one would contradict that record, and reconciling the two is a product decision rather than a recording action.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): no existing record covers read_bytes() or the truncated-versus-io split. Searches for read_bytes and for fault injection returned no hits on the former. The referenced blocker, debt record #30, was confirmed to be tech-debt/2026-12-28-janitor-has-no-public-entry-point-for-tests.md by alphabetical ordinal; that record is about the janitor's testability and is cited here as a dependency, not duplicated. 2026-12-28-t-load-metric-change-unobserved.md and 2026-12-28-restore-serialization-test-cannot-prove-fix.md both concern untested or unprovable behaviour but in different symbols and with different reasons. A new file was created rather than an append.
