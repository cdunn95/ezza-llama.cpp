# the restore-serialization test cannot prove the performance fix, by explicit owner decision

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tests/test-server-component.cpp, lines 5602-5613, the restore-serialization test.
- Confidence: CONFIRMED by an independent reviewer reading the test. Not reproduced.
- Observed evidence: Transcribed verbatim from an independent code review conducted by a reviewer with no prior context on the work.
  "MEDIUM D5: The restore-serialization test cannot prove the performance fix.

   - tests/test-server-component.cpp:5602-5613 explicitly acknowledges that it passes with the mutex held across the whole read.
   - Its assertions check only save/load integrity; timing is printed, not asserted.

   Correction: use a deterministic overlap hook or another non-flaky synchronization probe. The current test is only a measurement/integrity test."
- Owner decision (governing): The reviewer's suggested correction was NOT adopted. The owner's decision, which is recorded as governing, is: "measurement-only coverage plus a documented gap. No production testability hook. No timing-threshold assertion."
- Standing project standard: a documented gap beats a green test that proves nothing. When a test cannot honestly exercise the defect, the gap is stated plainly rather than defended or worked around. This is why the gap is recorded rather than papered over.
- Likely impact: the test's name implies it demonstrates improved restore serialization. It does not. It demonstrates that save and load remain correct, and prints a timing ratio that no assertion constrains. A reader who trusts the test name would believe a performance regression in this area would be caught. It would not be.
- Why outside scope: the owner explicitly decided the coverage is measurement-only with a documented gap, and prohibited both a production testability hook and a timing-threshold assertion. The reviewer's proposed correction conflicts with that decision and was not actioned.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked every existing record for one covering this test and this symptom before creating this file. No match. The nearest, all different symptoms, are 2026-12-28-test-group-count-does-not-reconcile.md (names a restore-serialization test only as a string present in a stale test binary; symptom is group-count reconciliation), 2026-12-27-file-lock-double-hold-test-false-confidence.md (test adequacy for a different test, test_file_lock_concurrent) and 2026-12-28-t-load-metric-change-unobserved.md (an unobserved metric change, not this test). No existing record carries the owner decision on measurement-only coverage, a testability hook or a timing-threshold assertion. A new file was created rather than an append.