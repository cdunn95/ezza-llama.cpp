# No expected-red marker mechanism exists in the test registration, so red-test state lives only in prose records

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Surfaced while correcting a record that had gone stale about expected-red test status, and raised as a DEFERRED observation during that work.
- Affected path / symbol: tests/test-server-component.cpp, test registration. Registrations are bare unconditional t.test("name", fn) calls, about 150 of them as of the time of writing. Line numbers are point-in-time and UNRELIABLE: other engineers are editing that file.
- Confidence: CONFIRMED as to the ABSENCE of a marker mechanism, by direct greps run read-only for this record, with a positive control on the same detector form. Not built, not run - no test was executed and no claim is made about any test's current pass or fail state.
- Observed evidence: All of the following were established by this session, read-only, against tests/test-server-component.cpp. No product file was edited and nothing was built or run.
  1. No marker string is present. A grep -c loop over the file returned 0 for each of: "deliberately red", "deliberately-red", "expected red", "expected-red", "expected to fail", "xfail", "XFAIL", "known red", "known-red", "KNOWN_FAILURE", "GTEST_SKIP", "DISABLED_", "TODO(", "FIXME".
  2. The zero counts are real absences, not a broken detector. Positive control on the identical loop form: "kv_disk_suspect_keeps_valid_replacement" returned 3 and "has_better" returned 2 in the same file. A second control confirmed the known-present test name is greppable at 3 occurrences.
  3. Registration is unconditional. grep -c 't\.test(' returned 150. A grep for registrations wrapped in a conditional on the same line, '^[[:space:]]*if .*t\.test\(', returned 0. Sample registrations are bare calls of the form t.test("roundtrip", [&](testing & t) { and t.test("kv_lock_handoff_preserves_cross_process_exclusion", test_kv_lock_handoff_preserves_cross_process_exclusion).
  4. No alternative skip or expected-fail idiom exists under the names searched: should_fail, expect_fail, allow_fail, skip_test, mark_test and red_test all returned no matches.
  5. The consequence has already occurred once, and is documented next door. /home/cdunn/projects/llama.cpp/tech-debt/2026-12-28-commit-message-undercounts-deliberately-red-tests.md asserted that kv_disk_suspect_keeps_valid_replacement was "expected to remain red until a separate fix lands in tools/server/server-cache-disk.cpp". That assertion silently became false when the fix landed, and nothing in the tree flagged it. It was found by a human reading, and is now recorded only as a struck-through clause plus a CORRECTION section in that record.
- Likely impact: Any record asserting expected-red status becomes silently stale the moment a fix lands, because nothing in the tree distinguishes a deliberately-red test from a fixed one. The suite reports zero failures in both states, so there is no automated signal that would surface the change; red-test state has to be carried in prose, and prose goes stale. This record is itself an instance of the class: the record it corrects is the record that went stale, and this mechanism gap is what allows that to keep happening.
- Why outside scope: Adding a marker mechanism would change test infrastructure, which was not requested. Changing the record convention for how expected-red state is carried is likewise not requested. The authorized work is the product remediation in tools/server/, and the requested outcomes remain correct without this.
  General: This is an incidental finding surfaced during the originating task. It is not required for any of the user's named deliverable.

## Why this is a separate record from 2026-12-28-commit-message-undercounts-deliberately-red-tests.md, and not an append to it

Recorder's dedup note (2026-12-28, recording segment). Searched this directory for expected-red markers, red-test state tracking, stale red records, the record convention, and the commit-message-undercounts record specifically. Keyword sweep covered: expected-red, expected red, deliberately red, known red, xfail, red test, expected to remain red, red-state, stale record. The only file matching any of those is 2026-12-28-commit-message-undercounts-deliberately-red-tests.md. It was read in full before deciding.

The two are different issues in both mechanism and remedy, so they are NOT merged:
  - Subject. That record's subject is a claim about a past, immutable artifact: that the message of commit a5368443e4 described a deliberately-red count that no longer matched the state it named, and did not mention a fifth test. Its own CORRECTION section is careful to keep that claim about the past separate from the staleness of the record. This record's subject is a property of the present test file: it has no mechanism by which a test can be declared expected-red.
  - Mechanism. That record's mechanism is a count in a commit message drifting from reality. This record's mechanism is the absence of any in-tree marker, which is why the drift is invisible.
  - Remedy. That record's remedy is exhausted and closed: commit messages are immutable history, so the correction can only live in a record, which is what it is. This record's remedy would have to be test infrastructure - some marker or registry the suite could consult - and that is a different kind of change entirely.
  - Relationship. This record is the mechanism that causes the class; that record is one instance of the symptom, and it is also itself a victim of the class. Its CORRECTION section already states, as its evidence item 2, that "There is no red-test marker mechanism to consult", but only as supporting evidence for one supersession. Promoting that to its own subject here does not restate that record and does not alter it.

Neither record is altered by this file. Cross-references run both ways by path.

## What this record does NOT establish

  - It does not establish that any test is currently red or green. No build was run and no test was executed for this record.
  - The claim that a recent full-suite run reported zero failures is SUPPLIED, attributed to the orchestrator from a build session, and was NOT measured by this session. It is cited only as context for why an expected-red and a fixed test are indistinguishable in the output; it is not evidence for this record's subject, which rests on the greps above.
  - The number of tests that were ever deliberately red is UNKNOWN and was not investigated. This record makes no inventory claim.
  - Whether a marker mechanism is desirable, or what form it would take, is UNKNOWN and deliberately not proposed. No solution is sketched here.
