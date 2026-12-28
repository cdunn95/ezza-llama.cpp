# The commit message of a5368443e4 undercounts the deliberately-red regression tests

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7. Surfaced while writing a new red-first regression test in tests/test-server-component.cpp.
- Affected path / symbol: commit a5368443e4, message body, final paragraph. Not a source file. The related registration site is tests/test-server-component.cpp.
- Confidence: CONFIRMED. The commit message text is a fixed artifact, and the test registration is verifiable in the test file.
- Observed evidence: As reported by the originating engineer.
  The commit message states, verbatim: "Adds six regression tests, four of which are deliberately red pending the file-lock and dedup-gate fixes."
  Since that commit, both of the fixes it names landed - the file-lock fix and the dedup-gate fix - so three of those four are no longer red.
  A fifth deliberately-red test has since been added, kv_disk_suspect_keeps_valid_replacement, ~~which is expected to remain red until a separate fix lands in tools/server/server-cache-disk.cpp~~ [SUPERSEDED 2026-12-28: this test now passes. See CORRECTION 2026-12-28 at the end of this file.]
  The message therefore describes a deliberately-red count that no longer matches the state it named, and it does not mention the fifth test.
- Likely impact: Cosmetic but misleading. Whoever reads a failure list against that commit message will find a count that does not match, and may misread an expected red as a regression.
- Why outside scope: Commit messages are immutable history and rewriting them is prohibited. The correction can only live in a record, which is what this is.
  General: This is an incidental finding surfaced during the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked every existing record in this directory by component and by symptom before creating this file. No existing record mentions commit a5368443e4, a deliberately-red test inventory, or a commit-message count. The keyword sweep covered: deliberate / deliberately, a5368443, "commit message", "expected failure", xfail, "six regression", "four of which", and kv_disk_suspect_keeps_valid_replacement. The nearest records, all different symptoms, are 2026-12-28-test-group-count-does-not-reconcile.md (test-group count arithmetic, no red-test inventory), 2026-12-28-stale-skip-residual-cases.md (a rescan hole in refresh()), and 2026-12-27-file-lock-double-hold-test-false-confidence.md (test adequacy for test_file_lock_concurrent). A new file was created rather than an append.

## CORRECTION 2026-12-28 (this record is stale about the present; its claim about a5368443e4 is not re-adjudicated)

Appended by a recordkeeping session on 2026-12-28. Nothing above was deleted or reordered. One clause was struck through IN PLACE and is marked [SUPERSEDED]. No product file, test, header or build file was edited. No build, no test run, no git write of any kind, no network request, no delegation.

Verified before writing, read-only:
  - HEAD is b0ea235213acd12a812812f1146616c048e3fa905dd (git rev-parse HEAD) and the working tree was clean (git status --porcelain returned nothing).
  - The message body of a5368443e4, verbatim from git log -1 --format=%B a5368443e4, does end with: "Adds six regression tests, four of which are deliberately red pending the file-lock and dedup-gate fixes." The quotation inside this record is accurate.

What was struck, and why. The struck clause is the only forward-looking status claim in this record: that kv_disk_suspect_keeps_valid_replacement would stay red until a further fix landed in tools/server/server-cache-disk.cpp. That fix has landed and the test passes.

Evidence for the supersession, established by reading. This session did not build and did not run the suite:
  1. The test is registered and runs unconditionally: tests/test-server-component.cpp line 7289, t.test("kv_disk_suspect_keeps_valid_replacement", test_kv_disk_suspect_keeps_valid_replacement). Its body is kv_body_disk_suspect_keeps_valid_replacement at line 5735. Both line numbers are point-in-time.
  2. There is no red-test marker mechanism to consult. A grep of tests/test-server-component.cpp for "deliberately red", "expected red", "expected-red", "xfail" and "known red" returns nothing, so no test in that file is marked as expected to fail.
  3. The mechanism the test depends on is now in the product code. tools/server/server-cache-disk.cpp compares physical identity, device and inode, at lines 301, 321-322 and 350-351 as of the time of reading (point-in-time). Commit b227e1587b "server : identify prompt cache files by physical instance" is the change to that file that supplied it. It and 6101acfe79 are the only two commits touching tools/server/server-cache-disk.cpp since a5368443e4 (git log a5368443e4..HEAD -- tools/server/server-cache-disk.cpp).
  4. 6101acfe79 "server : carry on-disk recency across an index refresh" rewrote the comment block above this test and removed the statement that remove() carries no device and no inode so that size is its only identity, which was the stated reason the test was red. Its message also records correcting five assertions that still expected a corrupt cache file to be deleted on read.
  5. Observed, supplied by the orchestrator from a build session and NOT measured by this session: the most recent full-suite run reported tests 151, assertions 1205, failures 0, exceptions 0, skipped 0, exit code 0, on two consecutive runs. Zero failures means no test in the suite is red, so the test named here is not red.

Current status of each test this record treats as expected-red:
  - kv_disk_suspect_keeps_valid_replacement: NOT RED. Evidence 1 to 5 above. Its "expected to remain red" premise is superseded.
  - The four tests the a5368443e4 message called deliberately red: NOT ESTABLISHED by reading, and not guessed. Neither this record nor the commit message names any of the four individually, so I cannot say which tests they were. What can be stated: this record already said three of the four were green when it was written, and evidence 5 means none of the four is red now, whichever tests they were.

What is NOT superseded, kept deliberately separate. The subject of this record is a claim about a past artifact: that the message of a5368443e4 described a deliberately-red count that no longer matched the state it named, and did not mention the fifth test. That claim is about the past and is not re-adjudicated here. Evidence 2 above shows only that no red marker exists in the test file today; it says nothing about what the message meant at that commit. This correction is that this RECORD is stale about the present. It is not a finding that the commit message was wrong, and it is not a finding that the commit message was right about the count either. The two statements are independent and neither supports the other.

The record's status line is left exactly as it was. Nothing here closes or reopens it. No new file was created for this correction; it is an append to the existing record.

ANNOTATION 2026-12-28 (later recording segment) - the suite count in evidence 5 above is now SUPERSEDED as a "most recent" figure, and this note exists only so two files do not disagree. Evidence 5 recorded tests 151, assertions 1205. A later full-suite run reported tests 152, assertions 1206, failures 0, exceptions 0, exit 0 - the +1 test and +1 assertion are one added test, kv_handoff_pickup_latency. That is a count change, NOT a change to this record's conclusion: failures were 0 before and 0 after, so the test named here is still not red, and evidence 5 still supports the same inference it supported when written. The 151/1205 figures were accurate for the run they describe and are left intact. See /home/cdunn/projects/llama.cpp/tech-debt/2026-12-28-d4-handoff-wake-consequence-correction.md, section "Measured evidence". The recorder did not build or run anything; the newer figures are supplied.
