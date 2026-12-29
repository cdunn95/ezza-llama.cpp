# kv_permit_thread_exclusivity fails 5 of 5 with two unexplained symptoms, and has no record

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: A coordinated build and full-suite validation that completed on 2026-12-28. No task identifier was supplied to the recorder. All evidence below is supplied by a build engineer from that run; the recorder ran no tests, read no test source and performed no diagnosis.
- Affected path / symbol: tests/test-server-component.cpp, the `kv_permit_thread_exclusivity` test. Related but undocumented symbols named by the reporting engineer: the liveness floor, the contention window, the 20000 ms bound and the last stage marker.
- Confidence: CONFIRMED by the reporting build engineer's runs and by its search of this directory. The absence of a record is CONFIRMED by that search, which the engineer reports by search term. Nothing here is independently verified by the recorder.
- Observed evidence: Transcribed as supplied.
- Likely impact: Unknown. A test that fails 5 of 5 with two different unexplained symptoms is a coverage hole: it cannot distinguish a real defect from a broken test.
- Why outside scope: This is a test-result and documentation finding, not a defect the recorder was asked to diagnose. Explaining the difference between the two failure messages requires investigation that was explicitly not performed.

## THE FAILURE

FAILS 5 OF 5 RUNS, BOTH IN ISOLATION AND IN THE FULL SUITE.

PRE-EXISTING, NOT CAUSED BY THE CURRENT CHANGE SET: it also failed in the prior baseline run, labelled `run-e`.

## NO RECORD EXISTED BEFORE THIS FILE

The reporting engineer searched this directory for `thread_exclusivity`, `liveness floor`, `contention window`, `20000 ms` and `last stage marker`. NO RECORD EXISTS for any of them.

That is the substance of this record as much as the failure is: a DETERMINISTIC 5-OF-5 TEST FAILURE WITH NOTHING WRITTEN DOWN ABOUT IT. The recorder independently re-ran those searches before creating this file and confirms zero hits at the time of writing.

## TWO DIFFERENT SYMPTOMS FOR ONE TEST, UNEXPLAINED

    isolation: check 3 failed (fewer successful acquires than the liveness floor...)
    suite:     HANG: ... passed 20000 ms, last stage marker 1

ISOLATION AND SUITE REPORT DIFFERENT FAILURE REASONS, AND NOTHING EXPLAINS THE DIFFERENCE.

NEITHER THE LIVENESS FLOOR NOR THE STAGE MARKER IS DOCUMENTED ANYWHERE IN THIS DIRECTORY, before or after this record. The meanings of both thresholds, what a low stage marker implies, and why the two modes fail differently are all unrecorded.

THE DIFFERENCE BETWEEN THE TWO MESSAGES WAS NOT DIAGNOSED HERE, BY INSTRUCTION. This record states that it exists and is unexplained. It offers no reconciliation, because none was sought.

## Not to be done from this record

- Do not diagnose the difference between the isolation and suite failure messages from this record. It is recorded as unexplained deliberately.
- Do not treat this failure as a regression from the current change set. It is pre-existing; it failed in `run-e` too.
- Do not read the absence of documentation for the liveness floor or the stage marker as evidence that they are unimplemented or misconfigured. They are simply not documented.
- Do not assume a cause. None is proposed, implied or admissible from this record.
- Do not re-run the test to reproduce this from this record. Reproduction is outside the authorised operation for this record.

Recorder's dedup note (2026-12-28, recording segment): searched this directory for `kv_permit_thread_exclusivity`, `thread_exclusivity`, `liveness floor`, `contention window`, `20000 ms`, `last stage marker`, `stage marker` and `HANG` BEFORE creating this file. All returned ZERO hits directory-wide, so no existing record covers this test or any of its undocumented thresholds. A new file was created rather than an append.

Neighbours checked and NOT merged: the `kv_permit` family records cover different subjects (`2026-12-28-kv-permit-fairness-gap-measurement-underflow.md`, a fairness-test measurement question) and none names this test.

No cause is proposed, implied or admissible from this record.
