# The orphan-tmp sweep's "one scan at a time" gate is not a gate: load and store are not atomic

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- KIND: PRODUCT DEFECT in the current tree. NOT a standalone fix request - it is SUBSUMED BY A SPECIFIED DESIGN THAT HAS NOT YET BEEN IMPLEMENTED. Read the "Subsumed by" section before acting on this record.
- Originating task: UNKNOWN - no task identifier was supplied to the recorder. The defect was established by an independent senior code trace and relayed by the dispatcher. The recorder ran no analysis on the code and read none of it.
- Affected path / symbol: `tools/server/server-cache-disk.cpp`, in `sweep_orphan_tmps()`. The load is at line 1669 and the store at line 1677, in blob `b251c814d4d5ec80c912e199d5aea838bbb0161c` (2875 lines). LOCATE BY SYMBOL `sweep_orphan_tmps` AS WELL AS BY LINE NUMBER, since the file has moved under readers.
- Confidence: CONFIRMED by an independent senior code trace. NOT confirmed by the recorder, who did not read the source.
- Observed evidence: Transcribed as supplied. The recorder's own contribution is limited to two checks: the file exists at the stated path, and its line count on disk is 2875, matching the stated blob size exactly.

## The mechanism

Up to 8 writer threads share a single `t_tmp_sweep` atomic, sized by `std::max(1, std::min(8, params.io_threads))`.

The check-and-set on that atomic IS NOT ATOMIC. It is a PLAIN LOAD followed by a PLAIN STORE rather than a compare-and-swap. Consequently N threads can EACH observe the deadline as due BEFORE ANY OF THEM WRITES THE NEW VALUE. All N then proceed.

The directory lock then serializes the scans. So the result is NOT corruption. It is N REDUNDANT SCANS WHERE ONE WAS INTENDED, and a gate that DOES NOT ADMIT ONE.

## Why it matters

This is the gate the orphan-tmp cleanup relies on for pacing. A gate that admits eight threads does not pace them. The intent - at most one scan in flight at a time - is not enforced by the code that claims to enforce it.

## SUBSUMED BY A SPECIFIED DESIGN THAT IS NOT YET IMPLEMENTED

A replacement design is ALREADY SPECIFIED and would close this as a side effect. It introduces a second atomic, `t_tmp_attempt`, and claims it with:

    t_tmp_attempt.compare_exchange_strong(next, -1)

which ELECTS EXACTLY ONE CLAIMANT. That design is COMPLETE AND REVIEWED BUT NOT YET IMPLEMENTED.

The consequences of that framing, stated explicitly so this record is not misread:

- THE DEFECT EXISTS IN THE CURRENT TREE. It is real, not hypothetical.
- IT IS NOT A STANDALONE FIX REQUEST. It is closed by the sweep-gate change that is already specified.
- IF THAT CHANGE SLIPS OR IS DESCOPED, THIS DEFECT SURVIVES AND NEEDS ITS OWN ATTENTION.

DO NOT "FIX" THIS INDEPENDENTLY. A local patch that adds an atomic check-and-set around the existing `t_tmp_sweep` gate would conflict with the specified `t_tmp_attempt` design, which solves the same problem by electing a claimant through a second atomic instead. Implementing this record on its own terms would produce two competing mechanisms for one pacing decision.

- Likely impact: The orphan-tmp cleanup's pacing does not hold under concurrent writers. Up to 8 threads can perform serialized scans in one sweep interval instead of one, so the work the gate exists to bound is bounded only by the directory lock. No correctness or data-loss implication is claimed: the directory lock serializes the scans, so the outcome is redundant work, not corruption.
- Why outside scope: This is a defect in a named product mechanism, surfaced during a recording task rather than during work on the sweep itself. It is not required for any of the user's named deliverables. Remediation is further foreclosed by the specified-but-unimplemented design above, which owns the fix.

## Tension with an existing record - flagged, not resolved

`2026-12-28-stale-serial-tmp-test-may-pass-on-timing.md` states at its line 32 that `sweep_orphan_tmps()` is NOT claimed defective, and that "the sixty-second cadence and the shared atomic are the designed behaviour".

THAT STATEMENT AND THIS RECORD PULL IN DIFFERENT DIRECTIONS on the shared atomic. That record's subject is test reliability, and its disclaimer is scoped to declining to call the cadence a defect; it is not an assertion that the gate's check-and-set is race-free. But a reader who lands there first would be told the shared atomic is fine.

THAT RECORD WAS NOT EDITED. Editing it was not authorised in this segment. This is reported to the dispatcher as a decision point rather than acted on, and it is itself an instance of the dependant-sweep shape recorded in `2026-12-28-no-dependant-sweep-mechanism-for-corrected-premises.md`.

## Not to be done from this record

- Do not implement a standalone atomicity fix for the `t_tmp_sweep` gate. The specified `t_tmp_attempt` design owns this.
- Do not read "subsumed" as "does not exist". The defect is present in the current tree.
- Do not treat the 60-second cadence as the defect. The claim here is about the check-and-set not being atomic, not about the interval.
- Do not read the line numbers as stable. Locate `sweep_orphan_tmps` by symbol.
- Do not read this record as authorising any edit to `tools/server/server-cache-disk.cpp`.

Recorder's dedup note (2026-12-28, recording segment): checked this directory before creating this file. Searches covered `t_tmp_sweep`, `sweep_orphan_tmps`, `compare_exchange`, `tmp_attempt`, `io_threads`, `orphan`, `gate`, "one scan at a time", `deadline`, `pacing`, "throttle the sweep" and "load followed by".

`compare_exchange` and `tmp_attempt` return ZERO hits directory-wide, so no record describes the CAS fix or the second atomic. "one scan at a time", "throttle the sweep" and "load followed by" also return zero hits. A new file was created rather than an append.

Neighbours checked and NOT merged, because none has this subject:
  - `2026-12-28-stale-serial-tmp-test-may-pass-on-timing.md` - names `sweep_orphan_tmps()` as the sole reclamation path and calls the 60-second cadence designed behaviour. Its subject is a TEST that passes on timing. The tension with this record is flagged above; it was not edited.
  - `2026-12-28-dropped-write-reextraction-cycle-has-no-give-up-bound.md` - cites `sweep_orphan_tmps` in its dedup note about reclamation.
  - `2026-12-28-file-lock-logs-create-directories-failure-on-every-attempt.md` - about lock-file creation, not sweep pacing.

No fix is proposed, implied or admissible from this record beyond the specified design named above.
