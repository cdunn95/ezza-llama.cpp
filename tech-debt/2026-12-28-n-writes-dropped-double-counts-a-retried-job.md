# n_writes_dropped can be incremented more than once for a single dropped job

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Incidental, surfaced during a completed segment while a full build and test run was being assessed. A precise task identifier was not supplied to the recorder.
- Affected path / symbol: tools/server/server-cache-disk.cpp, the return paths of write_job_to_disk(), specifically the sites that increment stats.n_writes_dropped. Reported at lines 2064, 2121, 2148, 2168 and 2205.
  LINE NUMBERS ARE POINT-IN-TIME AND UNRELIABLE. tools/server/server-cache-disk.cpp has been edited by other engineers during this workstream, including in the segment that produced this finding. The recorder did not open the file in this segment. Do not treat any line number above as current.
- Confidence: CONFIRMED BY CODE READING, as supplied. Not reproduced. The recorder did not open the source file and ran nothing in this segment.
- Observed evidence: Transcribed as supplied.
  n_writes_dropped is incremented BEFORE the function returns write_outcome::retry on at least one path. A job that fails twice and is then finally dropped therefore increments the counter TWICE but is dropped ONCE.
  The existing test at tests/test-server-component.cpp around line 1088 only asserts the counter is > 0, so it does not catch this. That line number is likewise point-in-time.
- Likely impact: A public counter over-reports drops by up to 2x for retried jobs. Anyone reasoning about write reliability from this counter will overstate the problem. The exposure is in the accuracy of an observability figure, not in the write path itself: no write outcome changes.
- Why outside scope: Fixing it changes the meaning of a production counter, which is a behaviour change that needs its own decision. No named requirement depends on it.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Relationship to the observed "expected 0, actual 4" - THE CAUSAL LINK IS UNCONFIRMED

A full build has now completed and run. kv_handoff_claim reports "no drops (expected 0, actual 4)". Four drops where zero were expected.

THIS MAY BE THE DOUBLE-COUNT MANIFESTING IN EXECUTION, OR IT MAY BE A GENUINE SEPARATE DEFECT. The causal link is UNCONFIRMED, and the observation is under ACTIVE DIAGNOSIS by another engineer. Do not read this record as asserting that link, and do not treat the four observed drops as evidence for or against the double-count in either direction.

Recorded here only so the two observations are not silently merged into a single story later. The separation is deliberate and should be preserved by anyone reading both.

## Why the existing test does not catch it

tests/test-server-component.cpp, around line 1088, asserts only that n_writes_dropped is greater than zero. An assertion of that form is satisfied by one increment and by two, so it cannot distinguish a correct count from an over-count.

That is the same discrimination problem already recorded for a different assertion in 2026-12-28-test-656-count-two-is-weak-evidence.md: an assertion is only as discriminating as the number of distinct behaviours that satisfy it. Cross-referenced as a related lesson, NOT as a duplicate subject. No change to that test is proposed or authorized here.

Recorder's dedup note (2026-12-28, recording segment): checked this directory by component and by symptom before creating this file. Searches covered n_writes_dropped, writes_dropped, n_writes_deferred, double count, counted twice, incremented twice, over-report, and the five reported line numbers. Exactly one existing record names the symbol, 2026-12-28-new-durability-failure-classes-have-no-stats-field.md, and it is about fields that are MISSING from the stats struct for two new failure classes. This finding is about an EXISTING field counting too much. Different subject, different direction, so a new file was created rather than an append.

Nearest neighbours, all read and all rejected as duplicates:
  - 2026-12-27-n-evictions-residual-inaccuracies.md - counter accuracy, but for n_evictions, n_kept and n_failed. Its mechanisms are ENOENT being classified as removed and TTL/suspect removals not being counted. It says nothing about a counter being incremented twice on a retry path.
  - 2026-12-28-new-durability-failure-classes-have-no-stats-field.md - the only record naming n_writes_dropped, and only as a list of fields that exist. It argues for ADDING fields, not for an existing field over-counting.
  - 2026-12-27-retry-loop-shape-persistent-unlink-failure.md - the only other record about a retry path in write_job_to_disk(). Its subject is a repeating unlink failure loop and wasted work; it does not mention any counter.
  - 2026-12-28-n-writing-increment-outside-loop-flush-suspected.md - matched on "increment" and on a counter that does not balance, but it concerns n_writing, the writer's in-flight counter, and its structure claim is annotated REFUTED. Different symbol, different mechanism.

No fix, remedy or test change is proposed, implied or admissible from this record.
