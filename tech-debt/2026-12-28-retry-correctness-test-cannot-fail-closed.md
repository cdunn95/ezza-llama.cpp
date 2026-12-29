# CLOSED negative result: the proposed "retry-correctness" regression test for the staging-memory change cannot fail for its stated reason

- Date: 2026-12-28
- Status: CLOSED - negative result, recorded to stop re-investigation. This is NOT open debt and requests no work. Do NOT re-specify the test described below; it was analysed and rejected for two independent reasons, both confirmed by code reading.
- Originating task: The staging-memory investigation completed 2026-12-28, section 4.4. A precise task identifier was not supplied to the recorder.
- Affected path / symbol: A PROPOSED test, never written. It would have exercised tools/server/server-cache-disk.cpp - save(), the idle gate ahead of the splice into names_writing, and the names_writing dedup path in write_job_to_disk().
- Confidence: CONFIRMED by code reading, as supplied. Neither reason below was established by running anything.
- Recorded to prevent: a future engineer re-specifying, re-deriving, or "fixing" this test after it has already been analysed and rejected.

## The test as originally specified

Save the same prompt twice in quick succession so that the second save() hits the names_writing dedup path, then assert that the committed file's CRC and size match the header. Its stated purpose was to catch a wrong early-release implementation writing EMPTY buffers on a retry.

## Reason (a) - THE ASSERTION CANNOT FAIL

The header CRCs are computed from the payload BEFORE the write. A consistently-empty payload therefore produces a SELF-CONSISTENT, VALID CRC. The assertion passes against both the correct implementation and the wrong one.

It would be green either way. This is precisely the "green test that proves nothing" failure mode, and it is the reason the test was rejected rather than merely found awkward.

## Reason (b) - THE DEDUP PATH IS NOT REACHED DETERMINISTICALLY

Between save() and the splice into names_writing there is an idle gate. With the default idle_seconds = 30 the second save lands while the first job is still pending and NOT yet in names_writing, so it takes the pending-duplicate-replacement loop instead - a different path that does not increment n_writes_dropped at all.

Reaching the dedup check requires idle_seconds = 0 AND the first job already spliced, which requires the writer to have woken. That is a race, not a guarantee. A test built on it would be timing-dependent.

Either reason on its own is sufficient to reject the test. Both were confirmed by code reading.

## What WOULD have had teeth, recorded so it is not rediscovered

Assert the committed file's payload LENGTH against an INDEPENDENT source of truth - the entry metadata returned by get_entries() - rather than against the file's own header. The defect being targeted is a payload written empty while the header stays internally consistent, so the only assertion that can see it compares the payload against something the write path did not itself produce.

IMPORTANT LIMIT ON THAT, recorded with it: it only bites once the section 4.4 change actually lands, and it HAS NOT LANDED. There is currently no buffer-release code in the tree at all. This is recorded as a direction that was considered, NOT as a test to write now, and it is not authorization to write one.

## Why this is recorded

To stop a future segment from spending a segment re-specifying a test that was already analysed and rejected, and to preserve the two reasons, which are not recoverable from the test's name or from its stated purpose. It requests no work and authorises none.

Follows the precedent set by 2026-12-28-prefix-removal-path-not-vulnerable-to-stale-index-closed.md, the other CLOSED negative result in this directory.

Recorder's dedup note (2026-12-28, recording segment): checked this directory by component and by symptom before creating this file. Searches covered the retry-correctness test, names_writing, dedup path, pending-duplicate replacement, idle gate, idle_seconds, CRC computed before write, self-consistent CRC, empty buffers, early release, payload length against get_entries, and section 4.4. No existing record covers a rejected test specification, and no record names names_writing. A new file was created rather than an append.

Nearest neighbours, all read and all rejected as duplicates:
  - 2026-12-28-restore-serialization-test-cannot-prove-fix.md - the closest in SUBJECT CLASS, an existing test that cannot prove what its name implies. But it concerns a test that EXISTS and SHIPS, its limitation was accepted by an explicit owner decision as measurement-only coverage plus a documented gap, and its subject is a timing assertion. This record is about a test that was never written and was rejected before writing, for a different reason: the assertion is unsatisfiable in principle.
  - 2026-12-28-is-committed-asserts-presence-not-content.md - the same underlying theme, a check that verifies less than it appears to. But that one is about a PRODUCTION predicate that could return true for stale content, a live latent defect, not about a rejected test specification.
  - 2026-12-28-test-656-count-two-is-weak-evidence.md - a test assertion that is weaker than a reviewer read it as. Different test, different assertion, and its status is DEFERRED rather than a closed negative result.
  - 2026-12-27-file-lock-double-hold-test-false-confidence.md - test inadequacy, but for test_file_lock_concurrent and for a different mechanism: a nanosecond-wide overlap window.
  - 2026-12-28-flush-returns-before-the-slice-is-freed.md - from the same staging-memory investigation, and it warns a future test author off a racy memory-release assertion. It is about ordering after flush(), not about the CRC self-consistency trap or the dedup-gate race documented here.

Note on provenance: every technical statement above is transcribed as supplied. The recorder did not open tools/server/server-cache-disk.cpp in this segment and ran nothing.
