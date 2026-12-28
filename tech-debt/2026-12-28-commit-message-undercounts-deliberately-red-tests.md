# The commit message of a5368443e4 undercounts the deliberately-red regression tests

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7. Surfaced while writing a new red-first regression test in tests/test-server-component.cpp.
- Affected path / symbol: commit a5368443e4, message body, final paragraph. Not a source file. The related registration site is tests/test-server-component.cpp.
- Confidence: CONFIRMED. The commit message text is a fixed artifact, and the test registration is verifiable in the test file.
- Observed evidence: As reported by the originating engineer.
  The commit message states, verbatim: "Adds six regression tests, four of which are deliberately red pending the file-lock and dedup-gate fixes."
  Since that commit, both of the fixes it names landed - the file-lock fix and the dedup-gate fix - so three of those four are no longer red.
  A fifth deliberately-red test has since been added, kv_disk_suspect_keeps_valid_replacement, which is expected to remain red until a separate fix lands in tools/server/server-cache-disk.cpp.
  The message therefore describes a deliberately-red count that no longer matches the state it named, and it does not mention the fifth test.
- Likely impact: Cosmetic but misleading. Whoever reads a failure list against that commit message will find a count that does not match, and may misread an expected red as a regression.
- Why outside scope: Commit messages are immutable history and rewriting them is prohibited. The correction can only live in a record, which is what this is.
  General: This is an incidental finding surfaced during the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked every existing record in this directory by component and by symptom before creating this file. No existing record mentions commit a5368443e4, a deliberately-red test inventory, or a commit-message count. The keyword sweep covered: deliberate / deliberately, a5368443, "commit message", "expected failure", xfail, "six regression", "four of which", and kv_disk_suspect_keeps_valid_replacement. The nearest records, all different symptoms, are 2026-12-28-test-group-count-does-not-reconcile.md (test-group count arithmetic, no red-test inventory), 2026-12-28-stale-skip-residual-cases.md (a rescan hole in refresh()), and 2026-12-27-file-lock-double-hold-test-false-confidence.md (test adequacy for test_file_lock_concurrent). A new file was created rather than an append.
