# the recorded baseline of 144 test groups does not reconcile with the source registration count

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tests/test-server-component.cpp, and the baseline build record.
- Confidence: the registration arithmetic is CONFIRMED by the author. The UNRESOLVED part is the discrepancy itself: the previously recorded baseline of 144 runtime groups does not match the 142 that HEAD's source implies, and the author could not explain the difference. Marked UNRESOLVED, not explained.
- Observed evidence: Transcribed verbatim from the test author.
  "147 textual t.test( lines; 146 are real registrations (one is a doc comment at :4292). At HEAD: 141 textual, 140 real. I added 6. 140 + 6 = 146. Consistent."
  "One registration expands into three runtime tests. test_responses_truncated_item_status at :1834 registers inside a loop over {"reasoning", "message", "function_call"}, so responses_truncated_item_status counts as 1 group in the source but 3 in the tests counter. I verified by brace-tracking the whole file that this is the only loop-expanded registration."
  "So: 146 source registrations = 148 runtime groups (145 literal + 1 expanding to 3)."
  "Your baseline of 144 groups does not reconcile with 140 registrations... Your 144 baseline was measured against a binary that predates some of my work."
  Live false-green risk: "build/bin/test-server-component is dated 21:24 yesterday; my file was last written 23:35. I checked the binary's strings: it contains kv_disk_stale_unlink_removes_valid_file and kv_disk_restore_serialization but not the other four. Running it as-is gives tests : 0 for the five-name filter and exit 0, looking like a pass."
  Verification rule that guards against it: "tests      : 5 is your proof the selection happened. Six spaces after tests, then ': '. If you see tests      : 0, the regex did not match and the exit code is still 0 - that is the trap you are guarding against."
- Likely impact: Any future comparison against "144 test groups" is unreliable. A run reporting a different count could be misread as a regression or as missing tests.
- Why outside scope: Reconciling it requires building and running against a known tree, which is not authorized in a recordkeeping segment. Recorded so the number is not trusted while unreconciled.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
