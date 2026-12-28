# refresh() indexes fingerprint fields it never reads from the file

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Implementation of a dedup-gate fix in the persistent prompt cache.
- Affected path / symbol: tools/server/server-cache-disk.cpp, function server_prompt_cache_disk::refresh(), the branch under the comment "the header of a known, validated file is not read again".
- Confidence: CONFIRMED as behaviour. ~~NOT currently a defect.~~ ANNOTATED 2026-12-28: PROVISIONAL, not withdrawn. ~~A second question on this same code is UNDER INVESTIGATION by the reviewer; see "Annotation 2026-12-28" below.~~ ANNOTATED 2026-12-28 (F1 correction) - SUPERSEDED. F1 is RESOLVED and REFUTED BY OBSERVATION, status EXECUTION-VERIFIED. See "Annotation 2026-12-28 - F1 refuted by observation" at the end of this file.
- Observed evidence: Confirmed by reading. ~~That branch looks up a previously known entry by name AND size and copies the entry's fingerprint fields (fp_valid, fp_tokens, fp_main, fp_drft, fp_checkpoints) from the old entry without opening the file.~~ ANNOTATED 2026-12-28: FALSE on the matching keys. At pinned commit c029cf0d11a595c280a3f62afd1f07e6b1407574 the branch matches on name AND PHYSICAL IDENTITY (device + inode) via same_file_identity(), not size. The entry carries an identity field snapshotted at line 472 and populated from the open handle at 516-524. This landed in b227e1587b7b9354d6a8d9551b6efdc146b6344f, dated after this record was written, so the staleness is expected rather than an author error. ~~Name and size are not identity: another replica can commit different content under the same name and the same size.~~ ANNOTATED 2026-12-28: SUPERSEDED as a statement about the current code. The concern was real when written and has since been closed. The branch now compares physical identity, so the exact scenario named here is what the code now rejects.
  Qualifier, carried as given: after the dedup-gate fix landed in this same workstream, ~~this is NO LONGER A DEFECT for the current consumer.~~ ANNOTATED 2026-12-28: PROVISIONAL. The reviewer has an open question (F1) on the refresh merge loop that bears on this conclusion. ~~It is recorded as UNDER INVESTIGATION, neither confirmed nor refuted, and was deliberately not investigated in this segment.~~ ANNOTATED 2026-12-28 (F1 correction) - SUPERSEDED. F1 is REFUTED BY OBSERVATION, status EXECUTION-VERIFIED. See "Annotation 2026-12-28 - F1 refuted by observation" at the end of this file. See "Annotation 2026-12-28" below. The gate now confirms any dedup candidate against the file itself before skipping the write, so it no longer relies on these fingerprints being true. The finding is that a FUTURE consumer of these fields would inherit the same trap.
- Likely impact: Low today. A future reader or consumer that trusts the fp_* fields without re-reading the file would silently act on stale data.
- Why outside scope: The named requirement is satisfied without changing it, and making refresh() reread every known header would add per-entry file I/O to every writer batch, which the code deliberately avoids.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

No existing record covered this. Checked by component (tools/server/server-cache-disk.cpp, refresh()) and by symptom (fingerprint fields copied without a read, name-plus-size used as identity, stale fp_* data) across all 39 records in this directory. The nearest records address different symptoms: 2026-12-28-stale-skip-residual-cases.md is about directory-mtime scan suppression in refresh(), and 2026-12-27-remove-identity-guard-size-only.md is about the remove() unlink guard, not about the fingerprint fields.

## Annotation 2026-12-28 - matching keys corrected; "not currently a defect" marked provisional

- Date: 2026-12-28
- Status: PARTIALLY CORRECTED. The matching-key claim is corrected below. ~~The "NOT currently a defect" conclusion is NEITHER withdrawn NOR confirmed; it is marked PROVISIONAL pending an open question from the reviewer.~~ ANNOTATED 2026-12-28 (F1 correction) - The pending question is now CLOSED: F1 is REFUTED BY OBSERVATION. The PROVISIONAL marker is left exactly as written. Whether that conclusion is restored to final is a separate decision this segment does not make.
- Originating task: the same correction segment as above; this is RECORD 2 of that set.
- Method: read-only, at the same pinned commit c029cf0d11a595c280a3f62afd1f07e6b1407574. Not executed; no build and no test was run.
- Confidence: the matching-key correction is CONFIRMED by reading the pinned snapshot. The provisional status of the defect conclusion is a scheduling fact supplied by the orchestrator, not a technical finding of this segment.

### Correction (a) - the branch matches on physical identity, not size

At the pinned snapshot the refresh branch matches a previously known entry on BOTH of:

- `cur.name == entry.name`
- `same_file_identity(cur.identity, entry.identity)`

at tools/server/server-cache-disk.cpp:528-530. `same_file_identity` is defined at line 294. Identity here is device plus inode, that is, physical file instance.

The entry carries an `identity` field. It is snapshotted at line 472 and populated from the open handle at lines 516-524. The comparison is therefore against the identity the file actually had when it was opened, not against a size.

This landed in b227e1587b7b9354d6a8d9551b6efdc146b6344f, "server : identify prompt cache files by physical instance", dated Mon Dec 28 05:49:31 2026 -0500, and it is an ancestor of HEAD. This record was written at 04:00:07 the same day, before that commit. The staleness is therefore expected and is not an author error: the record was accurate when written and went stale underneath it.

Consequence for the scenario this record names: a different replica committing different content under the same name produces a DIFFERENT inode, so `same_file_identity` returns false and the stale fingerprint is NOT copied across. The exact trap described is now closed by the code.

Corroboration, not contradiction: 2026-12-28-name-index-refresh-lookup-deferred.md already describes refresh as matching on name plus physical identity, at its lines 6 and 12. That record agrees with this correction and was written against the current code.

### ~~What is NOT resolved here - F1, UNDER INVESTIGATION~~ What is now resolved here - F1, REFUTED BY OBSERVATION

~~The reviewer has an open question, designated F1, concerning the refresh merge loop and whether it can preserve stale entries. It is attributed to the reviewer.~~ ANNOTATED 2026-12-28 (F1 correction) - SUPERSEDED as a live status. F1 is not an open question. It is CLOSED and REFUTED BY OBSERVATION, status EXECUTION-VERIFIED, on an empirical test that was written, built and run. See "Annotation 2026-12-28 - F1 refuted by observation" at the end of this file. The sentence is struck here rather than deleted because it is what the reviewer actually raised, and the refutation is only legible against the question as it stood. The attribution to the reviewer is unchanged and still true. This line previously carried no marker of any kind while sitting under a corrected heading and above a superseding annotation, so a reader who searched this file for F1 and landed here would have found an open question with nothing to qualify it.

~~F1 is recorded here as UNDER INVESTIGATION. It is NEITHER confirmed NOR refuted.~~ ANNOTATED 2026-12-28 (F1 correction) - SUPERSEDED. F1 is now REFUTED BY OBSERVATION, status EXECUTION-VERIFIED, on an empirical test that was written, built and run. It was deliberately not investigated in this segment: the senior engineer editing tools/server/server-cache-disk.cpp concurrently owns that investigation, and reading that file as authoritative was explicitly ruled out for this segment.

~~Because F1 bears on whether these fingerprint fields can still go stale by a path other than the matching keys, the conclusion "NOT currently a defect" cannot be carried as final.~~ ANNOTATED 2026-12-28 (F1 correction) - The premise of this sentence is closed: F1 is refuted, so it no longer holds that conclusion open. The PROVISIONAL marker itself is NOT lifted here; no one has re-adjudicated it, and this segment makes no technical call. It is marked PROVISIONAL above by strikethrough, not deleted, and it is not upgraded to confirmed either.

### Why this is outside scope

Documentation only. No product file was edited, nothing was built, no test was run, and no git write was performed. The matching-key correction required no code change, because the code is already correct. ~~F1 is not this segment's to resolve.~~ ANNOTATED 2026-12-28 (F1 correction) - That sentence described the earlier recording segment only, where it was accurate. F1 has since been settled by execution in a different segment, and the result is recorded in the next section. The rest of this paragraph still describes that earlier segment and is not superseded.

## Annotation 2026-12-28 - F1 refuted by observation

- Date: 2026-12-28
- Status: F1 is REFUTED BY OBSERVATION. This closes the question that was carried above as UNDER INVESTIGATION. The UNDER INVESTIGATION wording is struck through in place, not deleted.
- Originating task: the same prompt-cache disk workstream. A reviewer raised F1, the claim that the refresh merge loop can preserve a stale entry. It was recorded above as open and unresolved. An empirical test has since been written, built and RUN, and it refutes F1.
- Affected path / symbol: tools/server/server-cache-disk.cpp, server_prompt_cache_disk::refresh(), the merge loop and its `changed` flag, and the if/else deletion branch around lines 590-596. Line numbers are point-in-time.
- Confidence: EXECUTION-VERIFIED. This is a STRONGER status than the reading-based CONFIRMED used elsewhere in this directory, and the distinction is deliberate and should be preserved. Most records here were settled by reading code at a pinned commit. This one was settled by running code. Do not downgrade it to reading-based confidence on a later pass, and do not upgrade anything else in this record to execution-verified on its strength.
- Method and attribution: TRANSCRIPTION ONLY. This segment did not build, did not run, did not open tools/server/server-cache-disk.cpp, and did not open tests/test-server-component.cpp. Both files were in flight with another engineer. Everything technical below is supplied verbatim by the agents who built and ran the test, and by the senior engineer who supplied the mechanism. It is recorded as supplied and attributed to them.

### The verdict, verbatim as supplied

> "THE VERDICT
>  SCENARIO 1 (external replacement): F1 is REFUTED (Position B). Test PASSED, 12 of 12 assertions.
>  The index holds the NEW inode after the refresh.
>
>  SCENARIO 2 (external deletion): F1 is REFUTED (Position B) on the observation - but the test binary
>  reports FAIL because of a wrong expected count in my own guard assertion. The deleted name is GONE
>  from the index. Both discriminating assertions PASSED."

### The evidence for scenario 1, which is the airtight one

> inode indexed = 14950332, inode on disk = 14950332
> inode after the replacement = 14950333
> after the refresh: entries = 2, name indexed = 1, inode in the index = 14950333

The agent's own words on why this is conclusive:

> "only a scan can learn inode 14950333, so a matching new inode proves the refresh ran."

The force of it: the index ends up holding an inode that existed nowhere before the scan. Retaining a stale entry cannot produce an inode the refresh never saw. That is why scenario 1 is treated as airtight and scenario 2 is not.

### The mechanism, supplied by the senior engineer who refuted it before the test was run

> "const auto old = std::find_if(known.begin(), known.end(), ...);
>  const bool changed = old == known.end() || !same_file_identity(old->identity, cur->identity);
>
>  `known` is the snapshot taken before scanning, while `cur` is the live in-memory entry. An external
>  replacement changes the scanned entry, not `cur`. Therefore, for a normal external replacement:
>  `old` and `cur` still have the same physical identity. `changed` is false."

> "The reviewer incorrectly treated `changed` as a comparison between the known entry and the scanned
>  entry."

That single misreading is the root of F1. `changed` compares the pre-scan snapshot against the live in-memory entry. It is not a comparison between the known entry and what the scan found. An external replacement moves the scanned entry, not `cur`, so the two sides of `changed` still agree and the flag stays false.

### The line-number contradiction is resolved, and neither agent miscited

Two agents quoted different line ranges for the same code and it looked like one of them had misread. It did not happen. Supplied verbatim:

> "590-596 is the deletion branch (it == merged.end(), i.e. the name is absent from the scan). Position
>  A's '590-593 splice the deleted entry back' points at the splice on 592. Position B's '593-595 erase
>  cur' points at the erase on 594. They are the two arms of the same if/else, and which one runs is
>  exactly the disputed value of `changed`. Neither agent miscited a line."

Both quotations were accurate. They named the two arms of one if/else. Which arm executes is precisely the value of `changed` that F1 disputed, so the apparent citation conflict was a symptom of the dispute, not evidence about it.

### Limits. Recorded, not smoothed over.

a. Scenario 2's test binary reported FAIL. The failure was a GUARD assertion whose expected count the author set to 2 when the correct value is 1. Both DISCRIMINATING assertions passed. The author flagged the inversion explicitly: "the value 2 is what the DEFECTIVE behaviour would have produced. The observed value 1 is the CORRECT outcome. My guard asserted the defect's number." A guard fix is in progress. The observation stands regardless of that fix, because the wrong number is the guard's, not the observation's. ANNOTATED 2026-12-28 (count disambiguation) - DO NOT MERGE THIS "2" WITH THE "2" IN 2026-12-28-test-656-count-two-is-weak-evidence.md. Same numeral, different test, opposite valuation. HERE: this is the NEW purpose-built scenario-2 test written for the F1 refutation, where the correct expected count is 1 and 2 is what the DEFECTIVE behaviour would have produced. THERE: lines 26 and 28 of that record concern the PRE-EXISTING test at tests/test-server-component.cpp:655-656, where the expected count of 2 is the CORRECT outcome and a surviving stale entry would make it 3. The two "2"s are not the same quantity and neither record is in error. A reader who merges them sees a flat contradiction that does not exist.

b. The agent could NOT determine which code path dropped the deleted name in scenario 2 - whether it was the refresh() merge or a stale/suspect check elsewhere in the writer path. Scenario 1 IS airtight on this. Scenario 2 is not. Do not read the scenario 2 result as locating the mechanism.

c. The test simulates the external replica IN-PROCESS via rename plus copy_file, and unlink. It does not exercise real two-process contention, because two fds in one process contend on flock. The physical precondition is nevertheless real and verified by stat: the inode genuinely moved. What is simulated is the concurrency, not the filesystem state.

d. load() CANNOT discriminate this class of defect. It returns false whether the entry was stale or genuinely gone. Only index-membership checks are usable signals here. Any future probe of this area must assert on index membership, not on load().

e. The tests are ~~NOT committed and NOT pushed.~~ ANNOTATED 2026-12-28: SUPERSEDED as of a point in time. Committed as 180d9fc74f3c1aa1050ef9122f0bdcf6f7508f85; not pushed at the time of that annotation. Nothing here is deployed.

### What this record does NOT say

- F1 is not confirmed. It is refuted.
- Nothing was fixed. No product code changed. The senior engineer reverted all provisional edits and the tree is clean of them. A refuted claim is not a repaired one.
- ~~The tests are not committed, pushed or deployed.~~ ANNOTATED 2026-12-28: the first two are superseded as of a point in time - committed as 180d9fc74f3c1aa1050ef9122f0bdcf6f7508f85, not pushed at the time of that annotation. NOT deployed still stands.
- No claim is made that the dispatch stall, or any other behaviour, was measured beyond what is quoted above.

### Cross-reference

The reviewer's other supporting citation, tests/test-server-component.cpp:655-656, is corrected in a separate record: 2026-12-28-test-656-count-two-is-weak-evidence.md. That record covers both halves of the correction: that the reviewer miscounted the test's setup, and that the expected count of 2 is weaker evidence than it looks because "no refresh ran at all" produces the same number. ANNOTATED 2026-12-28 (count disambiguation) - The "expected count of 2" named in the sentence above and the "expected count" disputed in Limits item (a) above are NOT the same quantity, and they carry opposite valuations. The one in this sentence belongs to the PRE-EXISTING test at tests/test-server-component.cpp:655-656, where 2 is the CORRECT outcome. The one in Limits item (a) belongs to the NEW purpose-built scenario-2 test, where 2 is what the DEFECTIVE behaviour would have produced and 1 is correct. Full disambiguation is annotated at both of those sites.

### Why this is outside scope

Recordkeeping only. This segment wrote documentation under tech-debt/ and nothing else. No product file was edited, no test file was opened, nothing was built, no test was run, no git write was performed, no network request was made, and no further investigation was undertaken. F1 required no code change, because the code was already correct on the disputed point.
