# kv_permit_cap_children discards every child result, so the parent reports zero totals when children counted real work

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: A senior reviewer running the test suite under strace, 2026-12-28. A precise task identifier was not supplied to the recorder and is marked UNKNOWN.
- Affected path / symbol: tests/test-server-component.cpp, the `kv_permit_cap_children` test, around lines 4766-4867.
  LINE NUMBERS ARE POINT-IN-TIME AND UNRELIABLE. They were read from a working tree that other engineers were actively editing. Do not treat them as current. The mechanism, not the line numbers, is the durable part.
- Confidence: CONFIRMED BY EXECUTION AND STRACE. This is the strongest evidence class in this directory: the behaviour was observed running, and strace independently corroborates what the children did. The recorder did not run anything in this segment; the evidence is transcribed as supplied.
- Observed evidence: Transcribed as supplied.
  The test forks SIX children. Each child attempts up to 5000 iterations of nonblocking acquisition on two slots, sleeps 2 ms and releases on success, writes `{count, deferred}` to a pipe, and exits 0 ONLY when it reached 20 successful acquisitions.
  The parent reads each child's pipe result and then waits on it, printing a result line only after all six reads and waits complete.
  Observed output:

      kv_permit_cap_children: max_holds=1 total=0 deferred=0
      all children done: FAILED
      no loss at scale: FAILED
      deferral accounting visible: FAILED

  Strace confirms every child DID write its 16-byte result and exited with status 1. One child reported `count=1, deferred=9998`; the others reported `count=0, deferred=10000`.
  The parent's printed `total=0` and `deferred=0` are therefore WRONG. They reflect the parent discarding results from children that did not exit 0, not the children's actual counts.
- Likely impact: A test failure that reports misleading numbers. An operator or engineer reading `total=0 deferred=0` concludes no work happened at all, when in fact one child acquired a permit and the others attempted 10000 nonblocking acquisitions each. The test cannot distinguish "nothing was attempted" from "everything was attempted and all of it failed", which are very different defects.
- Why outside scope: It is a test-observability defect, not a product defect. Fixing it means changing what the parent prints, which is a change to test code belonging to a workstream that is currently blocked on other things. No named requirement depends on it.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## THE UNRESOLVED QUESTION - carried, not resolved

The children acquired essentially nothing: zero or one permit out of 10000 nonblocking attempts each. WHY is not established, and this record does not establish it. Two explanations remain open and NEITHER is asserted:

  (a) A PRODUCT starvation or livelock in nonblocking ticket acquisition.
  (b) A TEST defect - requiring 20 successful NONBLOCKING acquisitions within 5000 attempts may be an assumption rather than an API guarantee.

Do not read this record as choosing between them. The reporting defect above is confirmed regardless of which explanation is correct, because the parent printed zeros in both cases.

## The earlier hang, and why its evidence is not clean either

A separate earlier report attributed a 420-SECOND HANG in this same test to something else. That hang DID NOT REPRODUCE on a later run, which completed in about 6.4 seconds and failed deterministically instead.

CAVEAT, recorded because it bounds the weight of that run: the later run happened WHILE A COORDINATED BUILD WAS IN FLIGHT, so the binary that produced it is OF UNKNOWN GENERATION. It cannot be treated as a clean measurement of the current source.

The hang and the acquisition failure MAY BE TWO DIFFERENT THINGS. The evidence for neither is clean. This record takes no position on their relationship.

## What this test covers that the deployment does, and does not, care about

Recorded because it bounds the priority of this finding in both directions.

This test exercises real `fork`, PID-liveness, ticket-file and `flock` behaviour. The owner has confirmed the deployment runs ONE container with model duplicates inside ONE server process, so those exact CROSS-PROCESS paths are NOT used by the deployment.

However, NONBLOCKING ACQUISITION CONTENTION IS relevant in-process, because separate file descriptors in one process DO contend on `flock`. So part of this test covers ground the deployment does care about.

The practical reading: the fork-specific machinery may be dead weight for this deployment, but the contention behaviour is not, so the acquisition question in the section above is not dismissible on topology grounds.

## Not to be done from this record

- Do not treat `total=0 deferred=0` as a measurement of anything. It is a discarded-results artefact.
- Do not resolve the open question above as part of unrelated work on this test.
- Do not read the 6.4-second run as clean evidence; the build was in flight.

Recorder's dedup note (2026-12-28, recording segment): checked this directory before creating this file. Searches covered `cap_children`, `kv_permit_cap`, `max_holds`, "no loss at scale", "deferral accounting", `discards`, "child result" and `pipe`. ZERO hits on the test name, on `kv_permit_cap`, on `max_holds`, on both assertion names, on "child result" and on `pipe`. The single `discards` hit is unrelated. A new file was created rather than an append.

Nearest neighbours, all read and all rejected as duplicates:
  - 2026-12-28-kv-permit-pool-has-no-positive-observability.md - the closest in SUBSYSTEM and in being an observability gap, but it concerns the PRODUCT emitting no positive log line for a zero-slot bail out, established from deployment logs. This record is about a TEST parent discarding child results. Different artefact, different layer, and that one is about production visibility while this one is about diagnostic output.
  - 2026-12-28-test-group-count-does-not-reconcile.md - a counting discrepancy in the same file, tests/test-server-component.cpp, but about reconciling a recorded baseline of 144 groups against source registrations. Not about child results or failure reporting.
  - 2026-12-28-test-656-count-two-is-weak-evidence.md - the nearest in THEME, a test count that is weaker evidence than a reader took it for. Different test, different assertion, and its defect is evidential weight rather than discarded output.
  - 2026-12-27-file-lock-double-hold-test-false-confidence.md - a test giving false confidence, but about test_file_lock_concurrent and a nanosecond-wide overlap window.
  - 2026-12-28-restore-serialization-test-cannot-prove-fix.md - a test that cannot prove what its name implies, but about a timing assertion in a test that ships as measurement-only coverage by owner decision.
  - 2026-12-28-n-writes-dropped-double-counts-a-retried-job.md - a counter that over-reports, but in production stats, not in test output.

No fix, remedy or test change is proposed, implied or admissible from this record.