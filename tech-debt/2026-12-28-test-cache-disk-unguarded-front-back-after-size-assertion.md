# eleven sites dereference get_entries().front() or .back() after an assertion that does not halt execution

> CORRECTED IN PART - 2026-12-28. The site count in the title and body below is WRONG. The reporter's survey found TEN unguarded front()/back() sites, not eleven. The finding itself still stands and is not retracted: unguarded dereferences after non-halting size assertions are a real defect class here. What is corrected is the arithmetic. Do not read the title as authoritative. See CORRECTION 2026-12-28 below.

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tests/test-server-component.cpp, eleven sites recorded by the reporting engineer at lines 381, 392, 429, 440, 442, 448, 462, 475, 488, 503 and 538. Line numbers are the reporter's and may have shifted.
- Confidence: CONFIRMED by reading. Not reproduced - no crash was observed at these eleven sites.
- Observed evidence: Transcribed verbatim from the reporting engineer.
  "Unguarded get_entries().front()/.back() after non-halting size assertions - originating task: this guard work. Path: tests/test-server-component.cpp, sites :381, :392, :429, :440, :442, :448, :462, :475, :488, :503, :538. Evidence: each is preceded by assert_equal(..., .size()) which records a failure but does not stop execution, so a failed save or scan reaches front() on an empty vector (UB). Status: confirmed by reading; not triggered by the current defect, which is confined to read()/load(). Impact: a future index-side regression would segfault the suite the same way this one did. Outside scope because it is a different root cause and fixing eleven sites exceeds the authorized segment."
- Confirming context (so this is not misread): The same engineer was dispatched to add guards after the suite segfaulted, and it did add two guards, both of which are now in the working tree.
  Site 1, symbol test_server_prompt_cache_disk: the checkpoints.front() dereference is now gated by "if (t.assert_true("a load was expected and did not happen, no checkpoint to read", !loaded.prompt.checkpoints.empty()))".
  Site 2, symbol test_cache_disk_shared_ownership: the "*loaded.data.main" range-for is now gated by "if (t.assert_true("a load was expected and did not happen, no state to read", loaded.data.main != nullptr))".
  The engineer's reason for not fixing the eleven, verbatim: "They are the identical syntactic pattern - if the size assertion fails, execution continues into front() on an empty vector, which is UB. But they are not the crash's root cause: they depend on save()/the index scan, a different code path from read()/load(). The current defect cannot empty the index. I did not touch them because fixing eleven sites is a materially larger change than the authorized segment and would alter what those tests prove."
- Likely impact: a future regression on the index or save path would segfault the test suite partway through instead of reporting a failure, destroying the results of every test registered after the crash point. This already happened once in this workstream: a segfault at exit 139 produced no summary block at all.
- Why outside scope: the eleven sites share the syntax but not the root cause with the defect that was fixed, and the current defect cannot empty the index. Repairing eleven sites was judged a materially larger change than the authorized segment and would alter what those tests prove.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): no existing record in this directory covers this component and symptom. The nearest matches, all different symptoms, are 2026-12-28-test-group-count-does-not-reconcile.md (same file, test-group count arithmetic), 2026-12-27-file-lock-double-hold-test-false-confidence.md (test adequacy for a different test, test_file_lock_concurrent at :565-611) and 2026-12-28-p5-shadows-queue-overflow-eviction-in-cap-tight-configs.md (a test's coverage consequence under a different mechanism). No existing record mentions a front()/back() dereference, an empty-vector UB, or a non-halting size assertion. A new file was created rather than an append.

## CORRECTION 2026-12-28

Appended by a recordkeeping session on 2026-12-28. No product file, test, build, test run or git operation was performed for this correction. The recorder did not survey tests/test-server-component.cpp; the corrected count is transcribed as supplied.

- The count in this record is ELEVEN. A direct survey during the current segment found TEN unguarded front()/back() sites.
- Cause of the discrepancy, as supplied: line-number drift, and recorded lines that were comments rather than code.
- The line list in the Affected path / symbol field above (381, 392, 429, 440, 442, 448, 462, 475, 488, 503, 538) is therefore suspect as a set. Which specific lines were comments or drifted is NOT established here and was not determined by the recorder. Do not treat any individual line number in this record as verified.
- The underlying finding is NOT retracted. Unguarded front()/back() dereferences after a non-halting size assertion remain a real defect class in this file, and the two guards already added are unaffected by this correction.
- Confidence in the corrected count: CONFIRMED, as supplied by the surveying engineer. The recorder did not re-derive it.
- Status: unchanged. Still DEFERRED - requires explicit user dispatch. Nothing in this correction resolves the defect; it only fixes the arithmetic.

### Recorder's note on this correction, and on the pattern

- Decision recorded here, since the dispatcher left it open: the correction was APPENDED to this record rather than filed as a new file. Reason: the subject is this record's own arithmetic, and a separate record about a miscount in this record would split one subject across two files and leave the wrong number standing as the headline. The banner at the top of this file carries the correction so the wrong count is not read as current.
- Broader pattern, recorded as supplied: this is the THIRD instance in this directory of a record's arithmetic not surviving contact with the file. The other two were not identified by the reporter and were not searched for by the recorder.
- Nothing above was deleted or reworded. The title, the Status line and the original evidence are all left intact; only the banner and this section were added.