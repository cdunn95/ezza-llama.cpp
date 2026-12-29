# kv_permit_fairness gap measurement can underflow, so the test is not evidence in either direction

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Validation of the permit-pool work, 2026-12-28. Classified deferred by the engineer who observed it. A precise task identifier was not supplied to the recorder and is marked UNKNOWN. Not being fixed in scope.
- Affected path / symbol: tests/test-server-component.cpp, the `kv_permit_fairness` test. The gap measurement it prints as `max_gap_us`.
  LINE NUMBERS WERE NOT SUPPLIED for this finding, so none are recorded. Do not go looking for them; the mechanism is unknown and an unverified line range would be worse than none.
- Confidence: SPLIT, and deliberately so.
  - The UNDERFLOW VALUE is CONFIRMED BY OBSERVATION, across repeated isolated runs plus one full-suite run during a coordinated validation.
  - The MECHANISM IS UNKNOWN. Nobody has traced which subtraction produces it. Do not assert a mechanism, and do not treat anything below as one.
- Observed evidence: Transcribed as supplied. The recorder ran nothing, opened no source file, and re-derived nothing.

      run1:                  max_gap_us=18446744073709551229    failures : 2
      run2:                  max_gap_us=151                     failures : 0
      run3:                  max_gap_us=871                     failures : 0
      run-e (full suite):    max_gap_us=919                     PASS

  `18446744073709551229` is an unsigned 64-bit underflow in the gap computation, NOT a large but real latency.

  The test is also FLAKY. It failed in a filtered run and passed in the clean unfiltered run, with the passing runs showing ordinary values. The assertion that failed VARIED between runs: `bounded cascade` in one run, and `no cross-slot HOL` with `max_gap_us=862` in an earlier build's log.

## An arithmetic correction to the supplied description of that number

The supplied description said `18446744073709551229` is `2^64 - 55`. IT IS NOT. The recorder checked this before recording it, by two independent methods, because a wrong figure here would send a future reader chasing an offset that does not exist.

      2^64               = 18446744073709551616
      observed           = 18446744073709551229
      2^64 - observed    = 387          <-- the actual offset
      2^64 - 55          = 18446744073709551561   <-- NOT the observed value

The observed value is `2^64 - 387`. The supplied gloss is wrong by 332.

WHAT THIS DOES AND DOES NOT CHANGE. It does not touch the finding. The value is unambiguously in the unsigned wraparound range and is not a plausible real latency, so the underflow conclusion stands on the raw digits alone. The correction is to the ARITHMETIC OF THE GLOSS, not to the observation.

It is recorded because the raw number is the primary evidence and must be reproducible. Anyone who takes away "-55" and tries to reconcile it with the logged digits will fail, and may then doubt the observation that is actually sound.

STILL NOT ASSERTED: which subtraction produces the underflow, or why the offset is 387 rather than any other number. The mechanism remains UNKNOWN. No inference about clock ordering, measurement order or any other cause is drawn here or endorsed.

- Likely impact: A test whose measurement sometimes underflows CANNOT FUNCTION AS EVIDENCE EITHER WAY. A pass does not prove fairness held, and a fail does not prove it broke. Any conclusion drawn from this test during this programme is therefore weak, INCLUDING ANY CONCLUSION THAT IT PASSED. The run-e `PASS` in the table above is not a clean pass on this reading.
- Why outside scope: It is a test-observability defect, not a product defect. The test file is owned by another workstream that is actively editing it right now for a different purpose, so changing it would create an OWNERSHIP CONFLICT. No named requirement depends on it.
  General: This is an incidental finding surfaced during validation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## CAVEAT - the run table is NOT clean evidence. Carried, not resolved.

Some of the runs above happened WHILE THE TREE WAS BEING REBUILT.

Specifically: an earlier segment reported a 420-SECOND HANG in `kv_permit_cap_children` that did not reproduce on a later run - but that later run occurred WHILE A COORDINATED BUILD WAS IN FLIGHT, so the binary that produced it is OF UNKNOWN GENERATION.

THE SAME CONTAMINATION RISK APPLIES TO ANY RUN IN THE TABLE ABOVE WHOSE TIMING RELATIVE TO THE BUILD IS NOT CERTAIN. Which of the four runs those are was not established for this record. Do not present the table as clean evidence, and do not assume any particular row is clean.

## The permit pool has moved on since these runs were taken

Recorded because it bounds priority, and in the direction of LOWERING the weight of the fairness numbers.

The fix that eliminated that hang - `LOCK_EX | LOCK_NB` instead of a bare `LOCK_NB` in the ticket coordination lock - HAS SINCE BEEN VALIDATED. It:

  - removed 348 occurrences of `kv permit: ticket coordination lock failed: Invalid argument` across a full suite run;
  - fixed two tests outright;
  - eliminated the hang.

So the permit pool is IN A BETTER STATE THAN WHEN THESE FAIRNESS RUNS WERE TAKEN, and THE FAIRNESS NUMBERS MAY NOT DESCRIBE THE CURRENT CODE AT ALL.

This is a reason to treat the recorded values as historical, not a reason to dismiss them. It is also not a reason to re-run this test as part of unrelated work: the file is owned by another workstream, per the scope note above.

## The hang and the fairness failure may be unrelated

The 420-second hang was in `kv_permit_cap_children`. This finding is in `kv_permit_fairness`. They are DIFFERENT TESTS. Nothing in this record connects them, and nothing in this record claims the hang fix would have changed the fairness numbers. Recorded so the two are not silently merged into one story later.

## Not to be done from this record

- Do not read `max_gap_us` from this test as a measurement, in either direction.
- Do not assert a mechanism for the underflow. It is unknown.
- Do not propose a fix. None is admissible from this record, and the file is owned elsewhere.
- Do not treat the run-e PASS as exculpatory.

Recorder's dedup note (2026-12-28, recording segment): checked this directory before creating this file. Searches covered `fairness`, `max_gap_us`, "cross-slot HOL", "cross-slot", "bounded cascade", `underflow`, `unsigned`, "gap measurement", `2^64`, `flaky`, `kv_permit_fairness` and the raw value `18446744073709551229`. ZERO hits on every one of those except `flaky`, which returned two records, both read and both rejected. A new file was created rather than an append.

The adjacent record the dispatcher flagged was read, and it is the one named:
  - 2026-12-28-kv-permit-pool-has-no-positive-observability.md - same subsystem (`tools/server/server-kv-permit.cpp`, permit pool), and it IS an observability record, so it was checked against this one directly. It does NOT cover this finding, and the reason is a layer difference: that record is about the PRODUCT emitting no positive log line for a zero-slot bail out, established from seven deployment-log fetches over 5.5 minutes on 2026-12-28, and its subject is production invisibility. This record is about a TEST's own arithmetic producing a nonsense number, observed in test output. Different artefact, different layer, different evidence base. Neither mentions the other's subject. Not merged.

Other `flaky` hits, both read and both rejected:
  - 2026-12-28-restore-serialization-test-cannot-prove-fix.md - the word appears once, in a recommendation to replace a flaky synchronization probe with a deterministic overlap hook. Different test, and its subject is a test that cannot prove a fix.
  - 2026-12-27-file-lock-double-hold-test-false-confidence.md - a test giving no reliable coverage in either direction, which is the same SHAPE of conclusion as this record's "not evidence either way". But it concerns `test_file_lock_concurrent` and a nanosecond-wide flock overlap window, and its evidence is a reasoning correction rather than an observed underflow value. Different test, different mechanism. Cross-referenced as a related lesson, NOT as a duplicate.

Also checked and NOT merged, from the same subsystem: 2026-12-28-kv-permit-cap-children-discards-child-results.md concerns a DIFFERENT test (`kv_permit_cap_children`) and a different defect (the parent discarding child pipe results). It is recorded separately and neither record claims the other's subject.

No fix, remedy or test change is proposed, implied or admissible from this record.