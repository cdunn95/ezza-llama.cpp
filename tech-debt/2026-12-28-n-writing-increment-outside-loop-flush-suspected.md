# n_writing is ~~incremented outside the write loop and decremented inside it~~ ANNOTATED 2026-12-28: both halves FALSE, see "Annotation 2026-12-28" at the end of this file. - a SUSPECTED indefinite flush() block, reachability NOT established

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
  ANNOTATED 2026-12-28: the central structure claim in this record is FALSE on re-read. See "Annotation 2026-12-28" at the end of this file. The defect is REFUTED as described. The record is kept, not withdrawn, because the refutation is the finding.
- Originating task: Incidental. As supplied by the discovering agent: "incidental, found while confirming drain() terminates for my test's cleanup."
- Affected path / symbol: tools/server/server-cache-disk.cpp, function writer_loop(), member n_writing. Also named: flush().
- Confidence: SPLIT. Recorded in both directions, deliberately.
  - CONFIRMED, by reading: the code STRUCTURE. ~~The increment sits outside the write loop and the decrement sits inside it, so a batch that reaches the increment and then runs that loop zero times cannot reach the decrement. This part is not in doubt and is not speculative.~~ ANNOTATED 2026-12-28: FALSE on re-read at pinned commit c029cf0d11a595c280a3f62afd1f07e6b1407574. The increment at 1850 is inside a block opened at 1803 and closed at 1856, ahead of the loop header at 1864. The decrement at 1959 is inside a separate block opened at 1911, after the loop closes at 1895. The counter balances on every path through writer_loop(). The part that was called "not in doubt" was in fact wrong.
  - NOT ESTABLISHED: REACHABILITY. Nobody has shown that a caller can actually reach flush() in the state this requires. Stated plainly: this record does not establish that it can, and no record in this directory does.
  ANNOTATED 2026-12-28: this caution was correct and is now MOOT. The structure claim it protects is false, and flush() has no production caller. See Evidence 2 and Evidence 4 below.
  - UNKNOWN: IMPACT. Only a conditional is available; see below.
  - The finding as a whole is ~~SUSPECTED~~, not confirmed. Nothing in this record upgrades it. ANNOTATED 2026-12-28: "SUSPECTED" is no longer the right status word and is struck here. "Not confirmed" and "nothing in this record upgrades it" both STAND and are NOT struck. The status was accurate when written: the structure claim was then believed and the finding was unproven. What changed is that the structure claim underneath it is now FALSE on re-read, so the correct status is REFUTED AS DESCRIBED, not SUSPECTED. Nothing is upgraded to CONFIRMED; a refuted claim is not a confirmed one. See "Annotation 2026-12-28" at the end of this file.

- Observed evidence: transcribed verbatim from the discovering agent and recorded as supplied. The recorder did NOT open the file.

  "n_writing is left incremented when a writer exits with an empty batch.

   Originating task: incidental, found while confirming drain() terminates for my test's cleanup.

   Evidence: n_writing++ at line 1850 runs unconditionally once past the last/gate block; the only
   ~~decrement, n_writing-- at line 1959, is inside the body of
   `for (; it != jobs.end(); ++it)`.~~ ANNOTATED 2026-12-28: FALSE. Line 1959 sits inside a block opened at 1911, after the write loop closes at 1895, so it DOES execute on this path. When `stopping` is true and `jobs_pending` is empty, the writer
   skips the `if (!last)` early-continue, falls through with an empty slice, increments at 1850, runs
   the write loop zero times, and ~~returns at line 1966 without ever decrementing~~ ANNOTATED 2026-12-28: false. The decrement at 1959 executes before the exit at 1966.. flush() (line 2091)
   waits on `n_writing == 0`.

   Status: SUSPECTED. The code structure is confirmed; I did not confirm impact, because I did not
   check whether any caller can reach flush() on a cache that has been drained. I stopped there by
   design.

   ANNOTATED 2026-12-28: the structure claim in the evidence above is FALSE on re-read. See "Annotation 2026-12-28" at the end of this file.

   Likely impact: unknown. If reachable, flush() would block indefinitely.
  ANNOTATED 2026-12-28: MOOT. The structure is not as described, so the conditional fails. Independently, flush() has no production caller; see Evidence 4 below.

   Why out of scope: pre-existing, unrelated to the handoff wake predicate, in an excluded file, and
   my test never calls flush(). Not pursued."

- Likely impact: UNKNOWN. Recorded as a conditional only: IF a caller can reach flush() in this state, flush() would block indefinitely. That is the whole of the impact statement. No hang has been observed. No hang has been reported. No test, process, session or replica failure is attached to this record, and none may be inferred from it.

- Why outside scope: as supplied - pre-existing, unrelated to the handoff wake predicate, in an excluded file, and the discovering agent's test never calls flush(). Not pursued. The owner has not authorized investigation of it.

- Why this is recorded even though it is unconfirmed: the owner's stated requirement for this workstream is that 4 or more replicas run reliably over long sessions WITHOUT manual cache deletion or restarts. An indefinite block in flush() would match that failure mode exactly. A future reader should therefore be able to find this note and settle the reachability question. That is the reason for the record. It is a reason for INVESTIGATION BY THE OWNER'S EXPLICIT DISPATCH, and it is not a reason for action now.

- No fix or remedy is proposed, implied or admissible from this record. Speculative solution plans are excluded. The open question is reachability only.

- Concurrency note, so this record is not misread: a build session was running against this repository when the record was made, and tools/server/server-cache-disk.cpp and tests/test-server-component.cpp were in flight. The recorder did NOT open either file. Every line number above (1850, 1959, 1966, 2091) is point-in-time and unreliable; it may already have shifted. The structure statement, not the line numbers, is what was confirmed by the discovering agent.

Recorder's dedup note (2026-12-28, recording segment): searched this directory before creating this file for n_writing, flush(), writer counter, writer_loop(), empty batch, drain(), hang, blocks indefinitely, deadlock, stall, increment, decrement, counter, leaked, and the supplied line numbers. 52 records were present at the time of the search. No existing record covers this issue, so a new file was created rather than an append. The nearest records, all checked and all reused by none:

1. 2026-12-27-writer-loop-refresh-on-empty-shutdown-batch.md - the nearest, and it needed a judgement call. It concerns the SAME function and the SAME code path (a writer exiting with an empty batch at shutdown) and it even relies on the same fall-through past the `if (!last)` guard. It was judged a DIFFERENT issue and not merged. Reason: its subject is that one full refresh() runs per writer thread for that empty shutdown batch, with the impact stated as up to io_threads wasted directory scans once per process lifetime. It says nothing about n_writing, about the increment and decrement not balancing, or about flush() blocking. The remedy space differs completely: that one is absorbed as a side effect of the planned scan-avoidance design, this one ~~concerns a counter that may never return to zero.~~ ANNOTATED 2026-12-28: SUPERSEDED. That clause restates the leak claim, and the leak claim does not survive: the counter balances on every path through writer_loop(), so it does return to zero. See "Annotation 2026-12-28" at the end of this file. It is struck, not deleted, because it is the historical reason this record was not merged, and that framing is worth keeping even though the claim inside it is now false. The merge decision itself is not re-opened here. Same path, same trigger, different mechanism, different symptom, different consequence. Cross-referenced rather than merged, so that neither record is read as the whole story.
2. 2026-12-28-janitor-cannot-force-an-index-rescan.md - names flush() and quotes its predicate as waiting on `jobs_pending.empty() && n_writing == 0`, but its subject is the janitor's early return, not the writer's counter. Not merged. Note for a future reader, offered as a pointer and not as a conclusion: that record asserts that taking a batch always falls through to line 1850, and it does not address whether n_writing is then brought back to zero. Whether the quoted predicate is satisfiable in the state this record describes is not examined by either record.
3. 2026-12-28-writer-paths-have-no-exception-boundary.md - same two functions, different mechanism (no try block, an exception propagating off the writer thread) and different symptom (process termination rather than a block). It does not mention n_writing. Not merged.
4. 2026-12-27-n-evictions-residual-inaccuracies.md and 2026-12-27-kv-permit-possible-one-fd-reuse.md matched on "counter" or on a suspected concurrency shape but address other symbols. Not merged.

~~Corrections: none.~~ ANNOTATED 2026-12-28: superseded. This file now carries a correction. No prior content was struck through or superseded, because no prior record covered this.

## Annotation 2026-12-28 - the structure claim is FALSE; the defect is REFUTED as described

- Date: 2026-12-28
- Status: RESOLVED in the reviewer's direction. The structure claim this record is built on is WRONG, so the defect it describes does not exist as described. The record is kept, not deleted, because the refutation is the finding.
- Originating task: correction segment for three disputed records in this directory, dispatched by the orchestrator. This record is RECORD 1 of that set.
- Method: read-only. Source read at a PINNED commit rather than from the working tree, because tools/server/server-cache-disk.cpp was being edited concurrently by another engineer for an unrelated defect. Pinned commit c029cf0d11a595c280a3f62afd1f07e6b1407574, which was HEAD and origin/master when read. Every line number below refers to that snapshot. The working-tree file was not treated as authoritative and was not edited.
- Confidence: CONFIRMED as to control flow, by reading the pinned snapshot. NOT executed; no build and no test was run. The claim being refuted is structural, so reading is the appropriate evidence class for it.

### Evidence 1 - the two statements are in different blocks

`n_writing++` is at line 1850. It is inside the locked batch block that opens at line 1803 and closes at line 1856. Brace depth 3.

The write loop header `for (; it != jobs.end(); ++it) {` is at line 1864. Brace depth 2. It is a SIBLING of the 1803 block. Its body is lines 1865-1894 and it closes at line 1895.

`n_writing--` is at line 1959. Brace depth 3. It is inside a separate block that opens at line 1911, immediately after `std::lock_guard<std::mutex> lk(mutex);`, and that block closes at line 1962. Line 1959 is therefore AFTER the write loop closes at 1895, not inside it.

The record's central assertion - that the decrement sits inside the body of the write loop, so a loop running zero iterations skips it - is false on both halves. The increment is not outside the write loop in the sense meant; it is inside an earlier sibling block. The decrement is not inside the loop at all.

### Evidence 2 - the exact state the record names, traced

State taken from the record: `stopping` true, `jobs_pending` empty.

- Line 1811 `last = stopping` is true, so the `if (!last)` block at 1813-1826 is SKIPPED. That block holds the `continue` at 1815 and the idle-gate `continue` at 1824. Neither is reached.
- The slice loop at 1834 takes zero jobs. `jobs.splice` at 1840 moves nothing.
- Line 1850 `n_writing++` DOES execute. The record is right about this much.
- `refresh()` at 1858 runs.
- The loop at 1864 runs ZERO iterations, because `it == jobs.end()` on entry. The record is right about this much too.
- The retry-claim block at 1900-1909 runs.
- The block at 1911 is entered. Its inner loops skip, and `if (it != jobs.end())` at 1951 is false.
- Line 1959 `n_writing--` DOES execute. This is the step the record says cannot happen. It does happen.
- Then `jobs.clear()` at 1964, `if (stopping && jobs_pending.empty())` at 1966, `return;` at 1967.

The counter is balanced. `n_writing` is back to 0 on this path.

### Evidence 3 - no path between the two statements bypasses the decrement

The only early exit inside the write loop is `break` at line 1872, taken when a permit is unavailable. That break leaves the loop and falls through to line 1959 normally.

There is no `return`, no `continue`, no `throw` and no `goto` anywhere between line 1850 and line 1959 that can skip the decrement. The two statements sit on one straight-line path with only loop and conditional structure between them, and every branch of that structure rejoins before 1959.

`n_writing` is declared `std::atomic<int> n_writing = 0;` at tools/server/server-cache-disk.h:301. Across the whole pinned snapshot there is exactly one increment, exactly one decrement, and one read, which is inside flush(). There is no second counter and no reset path that could desynchronise it.

### Evidence 4 - flush() has no production caller

`server_prompt_cache_disk::flush()` is declared at tools/server/server-cache-disk.h:152 and defined at tools/server/server-cache-disk.cpp:2089-2092, where it waits on `jobs_pending.empty() && n_writing == 0`.

Every call site found is in tests/test-server-component.cpp, roughly 35 calls across `disk.flush()`, `disk_a.flush()` and `disk_b.flush()`. There is NO production caller.

The destructor at line 458 calls `drain()`, not `flush()`. `drain()` sets `stopping`, shuts the permits and joins the writer threads; it does not wait on `n_writing`. The only other non-mtmd `->flush()` in the tree is `tools/cli/cli-context.cpp:346 output_file->flush();`, which is an ofstream and unrelated.

So even if the structure claim had been right, the hang it describes would have been confined to test code.

### What survives of this record, and what does not

Survives: the record was honest. It recorded the structure as CONFIRMED and reachability as NOT ESTABLISHED, and it explicitly refused to upgrade the finding. That refusal was correct, and it is the reason the error was caught rather than shipped.

Does not survive: the structure claim itself. It was recorded as CONFIRMED by reading, and it is wrong. The lesson for future records here is narrower than "reachability was unproven": a reading-based CONFIRMED can still be wrong, and block structure around a counter has to be checked by depth, not by indentation.

### The one residual, and why it does not revive this record

An exception escaping between line 1850 and line 1959 would still skip the decrement, because there is no try block on the writer path. That is a real gap, but it is a different mechanism, a different symptom (process termination rather than an indefinite block), and it is already recorded separately in 2026-12-28-writer-paths-have-no-exception-boundary.md. It is not this record's claim, and it does not make flush() hang.

### Why this is outside scope

Correcting a tech-debt record is documentation. Nothing in the product changed, no build was run, no test was run, and no git write was performed. The defect described here does not exist, so there is nothing to fix. The wider reader-writer structure of writer_loop() was not audited beyond the two statements in dispute, and no such audit is proposed.

### Point-in-time caveat

All line numbers refer to the pinned snapshot c029cf0d11a595c280a3f62afd1f07e6b1407574. tools/server/server-cache-disk.cpp was being edited concurrently when this was read. If that file moves, these line numbers move with it; the block relationships described above are the durable part.
