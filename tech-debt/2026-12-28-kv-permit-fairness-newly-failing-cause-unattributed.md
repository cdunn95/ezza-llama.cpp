# kv_permit_fairness became newly failing in the full suite, and the cause is UNATTRIBUTED

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: A coordinated build and full-suite validation that completed on 2026-12-28. No task identifier was supplied to the recorder. All evidence below is supplied by a build engineer from that run; the recorder ran no tests, read no test source and performed no diagnosis.
- Affected path / symbol: tests/test-server-component.cpp, the `kv_permit_fairness` test. The two failing assertions are named `bounded cascade` and `FIFO arrival order`.
- Confidence: CONFIRMED that the test is newly failing and that the failure is deterministic. UNATTRIBUTED as to cause - see below, and do not read a cause into this record.
- Observed evidence: Transcribed as supplied from a single validation run reported by the build engineer.
- Likely impact: A fairness guarantee (FIFO arrival order across permit slots) may be broken under sustained contention, which is the exact regime the acceptance criterion concerns - 4+ concurrent replicas over long sessions without manual cache deletion or restarts.
- Why outside scope: This is a test-result finding surfaced by a validation run, not a defect the recorder was asked to diagnose. Attribution requires investigation that was explicitly not performed and was explicitly declined by the reporting engineer.

## THE CAUSE IS UNATTRIBUTED. This is the headline, not a footnote.

THE BUILD ENGINEER EXPLICITLY DECLINED TO ATTRIBUTE THIS FAILURE AND STATED THAT HE CANNOT DO SO HONESTLY.

No cause is recorded in this file, deliberately. Nothing below is a cause, a root cause, a suspected cause or a candidate explanation. The mechanism section further down is supplied context and is labelled UNVERIFIED HYPOTHESIS. Do not promote it.

## What is CONFIRMED

- Prior baseline run, pre-change-set, labelled `run-e`: 160 tests, 1217 assertions, 46 failures, 15 failing tests. `kv_permit_fairness` PASSED.
- Post-change-set, TWO INDEPENDENT full-suite runs (`run-f`, `run-g`): 160 tests, 1282 assertions, 7 failures, 4 failing tests, exit 1.
- THE FAILURE PROFILES ARE BYTE-IDENTICAL ACROSS BOTH RUNS. So this is DETERMINISTIC, NOT FLAKY.
- `kv_permit_fairness` fails 2 of 5 assertions in both runs: `bounded cascade` and `FIFO arrival order`.
- IT PASSES 10/10 IN ISOLATION. It fails deterministically ONLY when run as part of the full suite.
- IT IS THE ONLY GENUINELY NEWLY-FAILING TEST IN THE CHANGE SET. Every other failure was either already failing in the baseline or is documented by-design.

## KNOWN-AND-PUBLISHED, not hidden

ACTIONS TAKEN AND THEIR STATUS: the change set containing the identity fix HAS BEEN COMMITTED AND PUSHED, WITH THIS FINDING NAMED IN THE REPORT.

So this is a KNOWN-AND-PUBLISHED regression, NOT A HIDDEN ONE. It is recorded here for follow-up, not as an undisclosed risk. The recorder performed no git write and verified no part of the commit or push.

## TWELVE TESTS RECOVERED by the same change set, for context

Recorded so the change set is not read as a net loss. `cache_disk_shared_ownership`, `cache_disk_writer_exclusion`, `cache_disk_refresh_replacement`, `cache_disk_refresh_deletion`, `kv_handoff_claim`, `kv_defer_not_loss`, `kv_disk_restore_serialization`, `kv_disk_stale_unlink_removes_valid_file`, `kv_disk_dedup_gate_ignores_replaced_file`, `kv_disk_suspect_keeps_valid_replacement`, `kv_disk_suspect_reclaims_without_replacement`, `kv_disk_refresh_keeps_newer_recency`.

## UNVERIFIED HYPOTHESIS - context only. THIS IS NOT EVIDENCE. IT WAS NOT TESTED.

The following mechanism was supplied for context and is recorded strictly as an UNVERIFIED HYPOTHESIS:

- The change set fixed a guard in `server_prompt_cache_disk` that had been failing and hitting an early `return;`, truncating that test from 33 executed assertions to 81. Changing how much work earlier tests do, and what state they leave behind, can change what later tests inherit.
- `kv_permit_fairness` failing only in-suite and passing in isolation is CONSISTENT WITH suite-context dependence.
- CONSISTENT WITH IS NOT EVIDENCE OF. It was not tested. No experiment isolating suite context was run.

DO NOT RECORD, RESTATE OR ACT ON THIS AS A CAUSE. If it is ever promoted to a finding, it needs its own evidence.

## Tension with an existing record - flagged, not resolved

`2026-12-28-kv-permit-fairness-gap-measurement-underflow.md` concerns the SAME TEST but a different subject: that its gap measurement (`max_gap_us`) can underflow, so the test is not evidence in either direction.

THAT RECORD STATES AT ITS LINE 20 THAT THE TEST IS ALSO FLAKY, having failed in a filtered run and passed in the clean unfiltered run, with the failing assertion VARIED between runs.

THE NEW EVIDENCE HERE SAYS THE POST-CHANGE-SET FAILURE IS DETERMINISTIC ACROSS TWO INDEPENDENT RUNS. Those two statements are not obviously the same claim - one is about an earlier tree and a varied assertion, the other about the current tree and two fixed assertions - and the recorder did NOT reconcile them.

THAT RECORD WAS NOT EDITED. Editing it was not authorised in this segment. Flagged for the dispatcher as a decision point.

## Not to be done from this record

- Do not attribute a cause to this failure. The reporting engineer declined to, and none is recorded here.
- Do not treat the UNVERIFIED HYPOTHESIS above as a finding, a root cause or a lead to act on without independent evidence.
- Do not read the twelve recovered tests as cancelling this one out. They are different tests.
- Do not read "known-and-published" as "resolved" or "accepted".
- Do not re-run the suite to reproduce this from this record. Reproduction is outside the authorised operation for this record.

Recorder's dedup note (2026-12-28, recording segment): checked this directory before creating this file. Searches covered `kv_permit_fairness`, `fairness`, "newly failing", `regression`, `run-e`, `run-f`, `run-g`, "160 tests", `assertions`, `suite-context`, "in isolation", `bounded cascade` and "FIFO arrival".

`run-f`, `run-g`, "160 tests", `suite-context` and "FIFO arrival" return ZERO hits directory-wide, so no record covers a newly-failing-test regression of this kind. A new file was created rather than an append.

Neighbour checked and NOT merged, because its subject differs:
  - `2026-12-28-kv-permit-fairness-gap-measurement-underflow.md` - same test, different subject (measurement underflow, and the test being uninformative either way). It also records `run-e` and the `bounded cascade` assertion. The tension with its FLAKY claim is flagged above; it was NOT edited.

No cause is proposed, implied or admissible from this record.
