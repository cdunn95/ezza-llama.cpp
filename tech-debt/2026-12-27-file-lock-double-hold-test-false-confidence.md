# A pre-existing concurrency test gives false confidence on the file-lock double-hold

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tests/test-server-component.cpp, symbol test_file_lock_concurrent
- Confidence: ~~SUSPECTED. A separate engineer is currently re-verifying this claim and the verification has not returned. Do not state it as confirmed.~~ CONFIRMED (upgraded 2026-12-27). Source of upgrade: an independent lane re-read tests/test-server-component.cpp:565-611 and confirmed the finding - verbatim: "I re-read tests/test-server-component.cpp:565-611. D1 is accurate. I did not misread it." Scope unchanged: the confirmed fact is that the TEST is inadequate. This is still NOT a product defect, and it is still not a reason to treat the underlying double-hold as deferred - that is active authorized work with no debt record, by design.
- Observed evidence: Reported by a design lane as confirmed by reading. The test's critical section sets `held = true` then immediately `held = false`, so the detectable overlap window is nanoseconds. Over 8 threads x 50 iterations it will usually pass while the defect is live. It also asserts `n_acquired == 400`, which holds under the bug.
- Likely impact: A reviewer or CI gate reading this test as coverage of the double-hold would be misled.
- Why outside scope: It is pre-existing test code, and the file is owned by another engineer this phase.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Note: This is a test-adequacy finding, not a product defect.

## 2026-12-27 - Strengthening evidence from independent re-verification

Attribution: an independent re-verification that re-read tests/test-server-component.cpp:565-611.

~~Recorder's note: the Confidence field above is intentionally left at SUSPECTED. The second lane confirms the underlying finding, but this record's scope is test adequacy and that is unchanged, so the confidence marking is not upgraded.~~ (Superseded 2026-12-27: the independent lane returned and confirmed the finding, so the field-level Confidence above was upgraded to CONFIRMED. This note reconciled a SUSPECTED field against a CONFIRMED appendix; that purpose is now served.)

The finding is CONFIRMED by a second lane, and the mechanism is worse than originally reported. The test's critical section carries this comment at :593:

    // the internal mutex serializes the instance: nobody else may be inside

That comment states as an invariant exactly what the code contradicts. The internal mutex mtx is released when acquire() returns, so it does not serialize the instance across the critical section. The test therefore does not merely fail to detect the defect - it documents the defect's opposite as a guarantee, which is a stronger hazard than a missing assertion, because a future reader will trust it.

The original report said the test "usually passes while the defect is live." That was overstated and is corrected here: the test provides NO RELIABLE COVERAGE IN EITHER DIRECTION. Under the defect, thread B's acquire() returns from a flock syscall microseconds after A, by which point A has usually already cleared the held flag, so violation stays false. But with 8 threads x 50 iterations under heavy contention there is a nonzero chance of catching an overlap, making it flaky-weak rather than deterministically green. Either way it proves nothing, and assert_equal("all acquisitions", 400, ...) at :608 holds under the bug.

Additional consequence, relevant to whoever fixes the product defect: this test calls acquire() with no keep_waiting at :589, 400 times across 8 threads. Under a fix that makes a same-process sibling wait, the runtime profile changes even though the assertions still pass. NOTE: this is NOT a reason the fix is bad - a condition-variable design wakes on release with no polling latency, so the practical cost is small. It is recorded so that a future slowdown of this test is not misdiagnosed as a regression in the lock fix.
