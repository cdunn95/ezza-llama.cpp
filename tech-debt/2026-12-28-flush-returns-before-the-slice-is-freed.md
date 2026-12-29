# flush() returns before the slice is freed, so any memory-release assertion after it is racy

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: The staging-memory investigation completed 2026-12-28, which concerned debt record 2026-12-28-d6-dram-under-charge-premise-refuted.md. A precise task identifier was not supplied to the recorder.
- Affected path / symbol: tools/server/server-cache-disk.cpp, flush() and the final block of writer_loop().
- Confidence: CONFIRMED by code reading, as supplied. The recorder did not open the source file in this segment.
- Observed evidence: Transcribed as supplied.
  - flush() waits on jobs_pending.empty() && n_writing == 0.
  - The decrement of n_writing and the condition-variable notification happen inside the FINAL mutex block.
  - jobs.clear() runs AFTER that block.
  - So flush() can return while the slice is still resident.
- Likely impact: MEASUREMENT CORRECTNESS, not product behaviour. Any test or measurement that asserts memory release after flush() is racy by construction, in BOTH directions.
- Why outside scope: It is a measurement hazard rather than a product defect, and no named requirement depends on it. Recorded so a future test author does not write a racy assertion.
  General: This is an incidental finding surfaced during the staging-memory investigation. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Why this is a separate record from the n_writing one

2026-12-28-n-writing-increment-outside-loop-flush-suspected.md covers the SAME two symbols and the SAME ordering, but a different subject and the opposite symptom. It records a SUSPECTED INDEFINITE BLOCK in flush() - flush() never returning. That claim is annotated REFUTED in that record, because n_writing balances on every path.

This record is the converse and is not covered by it: flush() returns, and returns TOO EARLY for a memory-release assertion. Different symptom, different consequence, different action. Nothing in that record states that the slice can still be resident when flush() returns, and nothing there warns about racy assertions.

Two facts from that record bound this one, and both are load-bearing here:
  - Its Evidence 2 establishes the ordering this record depends on: n_writing-- at line 1959 executes BEFORE jobs.clear() at line 1964. That is the structural basis for flush() being able to return first. The line numbers there are point-in-time.
  - Its Evidence 4 establishes that flush() has NO PRODUCTION CALLER - roughly 35 calls, all in tests/test-server-component.cpp. That is why the impact here is stated as measurement correctness rather than product behaviour. The exposure is confined to test and measurement code.

A future reader should read the two together. Neither is the whole story.

## What is NOT claimed

No test has been observed failing because of this. No racy assertion has been found in the tree. The hazard is structural: the ordering permits an assertion that cannot be made reliable, and it is recorded so one is not written.
