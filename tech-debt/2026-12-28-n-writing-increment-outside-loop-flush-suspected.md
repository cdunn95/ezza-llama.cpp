# n_writing is incremented outside the write loop and decremented inside it - a SUSPECTED indefinite flush() block, reachability NOT established

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Incidental. As supplied by the discovering agent: "incidental, found while confirming drain() terminates for my test's cleanup."
- Affected path / symbol: tools/server/server-cache-disk.cpp, function writer_loop(), member n_writing. Also named: flush().
- Confidence: SPLIT. Recorded in both directions, deliberately.
  - CONFIRMED, by reading: the code STRUCTURE. The increment sits outside the write loop and the decrement sits inside it, so a batch that reaches the increment and then runs that loop zero times cannot reach the decrement. This part is not in doubt and is not speculative.
  - NOT ESTABLISHED: REACHABILITY. Nobody has shown that a caller can actually reach flush() in the state this requires. Stated plainly: this record does not establish that it can, and no record in this directory does.
  - UNKNOWN: IMPACT. Only a conditional is available; see below.
  - The finding as a whole is SUSPECTED, not confirmed. Nothing in this record upgrades it.

- Observed evidence: transcribed verbatim from the discovering agent and recorded as supplied. The recorder did NOT open the file.

  "n_writing is left incremented when a writer exits with an empty batch.

   Originating task: incidental, found while confirming drain() terminates for my test's cleanup.

   Evidence: n_writing++ at line 1850 runs unconditionally once past the last/gate block; the only
   decrement, n_writing-- at line 1959, is inside the body of
   `for (; it != jobs.end(); ++it)`. When `stopping` is true and `jobs_pending` is empty, the writer
   skips the `if (!last)` early-continue, falls through with an empty slice, increments at 1850, runs
   the write loop zero times, and returns at line 1966 without ever decrementing. flush() (line 2091)
   waits on `n_writing == 0`.

   Status: SUSPECTED. The code structure is confirmed; I did not confirm impact, because I did not
   check whether any caller can reach flush() on a cache that has been drained. I stopped there by
   design.

   Likely impact: unknown. If reachable, flush() would block indefinitely.

   Why out of scope: pre-existing, unrelated to the handoff wake predicate, in an excluded file, and
   my test never calls flush(). Not pursued."

- Likely impact: UNKNOWN. Recorded as a conditional only: IF a caller can reach flush() in this state, flush() would block indefinitely. That is the whole of the impact statement. No hang has been observed. No hang has been reported. No test, process, session or replica failure is attached to this record, and none may be inferred from it.

- Why outside scope: as supplied - pre-existing, unrelated to the handoff wake predicate, in an excluded file, and the discovering agent's test never calls flush(). Not pursued. The owner has not authorized investigation of it.

- Why this is recorded even though it is unconfirmed: the owner's stated requirement for this workstream is that 4 or more replicas run reliably over long sessions WITHOUT manual cache deletion or restarts. An indefinite block in flush() would match that failure mode exactly. A future reader should therefore be able to find this note and settle the reachability question. That is the reason for the record. It is a reason for INVESTIGATION BY THE OWNER'S EXPLICIT DISPATCH, and it is not a reason for action now.

- No fix or remedy is proposed, implied or admissible from this record. Speculative solution plans are excluded. The open question is reachability only.

- Concurrency note, so this record is not misread: a build session was running against this repository when the record was made, and tools/server/server-cache-disk.cpp and tests/test-server-component.cpp were in flight. The recorder did NOT open either file. Every line number above (1850, 1959, 1966, 2091) is point-in-time and unreliable; it may already have shifted. The structure statement, not the line numbers, is what was confirmed by the discovering agent.

Recorder's dedup note (2026-12-28, recording segment): searched this directory before creating this file for n_writing, flush(), writer counter, writer_loop(), empty batch, drain(), hang, blocks indefinitely, deadlock, stall, increment, decrement, counter, leaked, and the supplied line numbers. 52 records were present at the time of the search. No existing record covers this issue, so a new file was created rather than an append. The nearest records, all checked and all reused by none:

1. 2026-12-27-writer-loop-refresh-on-empty-shutdown-batch.md - the nearest, and it needed a judgement call. It concerns the SAME function and the SAME code path (a writer exiting with an empty batch at shutdown) and it even relies on the same fall-through past the `if (!last)` guard. It was judged a DIFFERENT issue and not merged. Reason: its subject is that one full refresh() runs per writer thread for that empty shutdown batch, with the impact stated as up to io_threads wasted directory scans once per process lifetime. It says nothing about n_writing, about the increment and decrement not balancing, or about flush() blocking. The remedy space differs completely: that one is absorbed as a side effect of the planned scan-avoidance design, this one concerns a counter that may never return to zero. Same path, same trigger, different mechanism, different symptom, different consequence. Cross-referenced rather than merged, so that neither record is read as the whole story.
2. 2026-12-28-janitor-cannot-force-an-index-rescan.md - names flush() and quotes its predicate as waiting on `jobs_pending.empty() && n_writing == 0`, but its subject is the janitor's early return, not the writer's counter. Not merged. Note for a future reader, offered as a pointer and not as a conclusion: that record asserts that taking a batch always falls through to line 1850, and it does not address whether n_writing is then brought back to zero. Whether the quoted predicate is satisfiable in the state this record describes is not examined by either record.
3. 2026-12-28-writer-paths-have-no-exception-boundary.md - same two functions, different mechanism (no try block, an exception propagating off the writer thread) and different symptom (process termination rather than a block). It does not mention n_writing. Not merged.
4. 2026-12-27-n-evictions-residual-inaccuracies.md and 2026-12-27-kv-permit-possible-one-fd-reuse.md matched on "counter" or on a suspected concurrency shape but address other symbols. Not merged.

Corrections: none. No prior content was struck through or superseded, because no prior record covered this.
