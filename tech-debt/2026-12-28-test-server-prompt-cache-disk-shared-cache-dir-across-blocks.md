# test_server_prompt_cache_disk block 5 still shares one cache directory, with blocks 1 through 4; blocks 6 and 7 now have their own

Previous title, superseded 2026-12-28 (struck, not removed - see CORRECTION 2026-12-28 below): ~~test_server_prompt_cache_disk shares one cache directory across blocks 5, 6 and 7~~

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: a triage session classifying seven failing assertions, 2026-12-28. The exact task identifier for that session was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: tests/test-server-component.cpp, function test_server_prompt_cache_disk, blocks 5, 6 and 7. No line numbers were supplied. [blocks corrected 2026-12-28: blocks 6 and 7 now have their own temporary directories; block 5 still shares with blocks 1 through 4.]
- Confidence: CONFIRMED, by code reading and by a runtime log showing two different cache file hashes inside the same block.
- Observed evidence: Transcribed as supplied from the triage session. The recorder did not re-derive it and ran no test.
  The test function test_server_prompt_cache_disk in tests/test-server-component.cpp ~~uses ONE shared cache directory across its blocks 5, 6 and 7.~~ [CORRECTED 2026-12-28: blocks 6 and 7 now each have their own temporary directory, so only block 5 shares a cache directory, and it does so with blocks 1 through 4 necessarily. See CORRECTION 2026-12-28.]
  Block 5 leaves corrupt cache files behind, ~~and those leftovers supply a valid fallback match that makes assertions in blocks 6 and 7 return a different result than they would in isolation.~~ [CORRECTED 2026-12-28: (a) blocks 6 and 7 no longer read that directory, so this fallback path no longer reaches them; (b) the attribution to "block 5's leftover corrupt files" is imprecise for the crc block - see MECHANISM CORRECTION 2026-12-28 below.]
  The triage identified this shared directory as the root cause behind ~~the seven stale assertions.~~ [CORRECTED 2026-12-28: the count is stale. Measured after the directory change, 5 of 63 assertions in that test remain red and 2 turned green; the full suite went from 8 failures to 5. The five remaining are stale expectations about deletion, not a regression. See CORRECTION 2026-12-28.]
- Likely impact: assertions in that test can pass or fail for reasons unrelated to what they name, which weakens regression detection in the very area being changed.
- Why outside scope: restating those assertions was not authorized, and the test file is owned by another workstream segment.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked the two existing records that touch this test file. 2026-12-28-test-cache-disk-unguarded-front-back-after-size-assertion.md covers unguarded get_entries().front()/.back() dereferences after non-halting size assertions at eleven sites, a different root cause and a different symptom. 2026-12-28-test-group-count-does-not-reconcile.md covers test-group count arithmetic. Neither covers cross-block cache directory sharing or leftover corrupt files acting as a fallback match, so a new file was created rather than an append.

## CORRECTION 2026-12-28

Appended by a recordkeeping session on 2026-12-28. No product file, test, build or git operation was performed for this correction; the directory change described below was made earlier by another engineer and is reported here as supplied.

### What is stale, and what is not

- Blocks 6 and 7 now each have their own temporary directory, created with fs::temp_directory_path() plus a random suffix, and removed with fs::remove_all() after the block's closing brace.
- Block 5 STILL shares the original directory with blocks 1 through 4, and does so NECESSARILY: it creates no files of its own and depends on files produced by earlier blocks. Giving it an empty directory would make get_entries().front() dereference an empty list.
- The change was 16 insertions and 4 deletions in tests/test-server-component.cpp, directory plumbing only, with no assertion added, removed or modified. The engineer who made it reported this exact staleness as a deferred finding.
- The effect was measured, not predicted. Before the change the test failed 7 of 63 assertions. After it, 5 of 63. The two that turned green are "load with a crc error" and "load version 2". The five that remain red are "broken file removed", "broken file deleted", "broken file removed by the scan", "crc file deleted" and "version 2 file deleted".
- Those five assert that corrupt files are deleted from disk, or that the index shrinks. The design deliberately quarantines corrupt files instead: a read that cannot validate marks the entry suspect, find() stops offering it, and a janitor holding the directory lock reclaims it later. So those five remain stale expectations and are NOT a regression.
- Full suite went from 8 failures to 5.

### MECHANISM CORRECTION 2026-12-28

The original record attributes the fallback to "block 5's leftover corrupt files". That is not quite right for the crc block. The engineer traced it: get_entries().front() at the start of the crc block names a leftover from an EARLIER block, not the file the block just saved, so the block flips the wrong file. The reason is mtime ordering - entries are sorted ascending by t_used in refresh(), and an earlier block truncates its target via fs::resize_file, which updates mtime, so that file sorts LAST rather than first.

In the version block, by contrast, the corrupted target IS the earlier block's leftover, and the fallback chain after it is suspect runs through the crc block's file and then to the version block's own file. So "earlier leftovers supply the fallback" is literally true there and not in the crc block.

The engineer discriminated between these two mechanisms using an observed result: if front() had named the earlier leftover in the crc block, the counter n_crc_errors would have been 0 and the assertion "crc error counted" would also have been red. It was green, which is only possible if the flip landed on the earlier block's file. That assertion is at tests/test-server-component.cpp:504 and remained green after the change, so the trace survived its own tripwire.

### Status

- The Status line above is left as DEFERRED. This correction records that part of the finding has been superseded by an authorized code change made elsewhere, and that the remaining five red assertions are stale expectations under the quarantine design. It does not mark the record fixed, and it does not authorize any further edit to tests/test-server-component.cpp.
- Nothing above was deleted or reworded. The original claims are struck through in place and the original title is preserved struck beneath the new title, following the convention in 2026-12-28-p5-shadows-queue-overflow-eviction-in-cap-tight-configs.md and 2026-12-27-tech-debt-directory-not-gitignored.md.
