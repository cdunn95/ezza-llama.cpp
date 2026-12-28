# the stale-skip rescan fix reduces the hole but does not close it in four cases

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbols refresh() and refresh_if_dir_changed().
- Background: A defect was found where refresh() skipped a stale entry but still advanced dir_mtime, so a later refresh_if_dir_changed() could decline to rescan and a valid replacement stayed unindexed. The fix moved the existing directory stat from after the scan to before it, at net zero additional syscalls.
- Confidence: CONFIRMED by an independent reviewer. Not reproduced - no case was observed at runtime.
- Observed evidence: Transcribed verbatim.
  The residual, from the independent review:
  "It is not true for every case:
   - Same-tick replacements can compare equal.
   - Filesystems with delayed or nonstandard directory-mtime behavior can suppress the rescan.
   - size_stream < 0 also produces stale_error without any directory modification, so the next scan can still be suppressed.
   - In-place truncation does not advance directory mtime, although the normal truncation path is classified as malformed and removed.
   Thus the hole is reduced, not completely closed."
  The author's own disclosed limitation:
  "Directory mtime has finite granularity. A replacement landing inside the same tick as the marker is still absorbed. That is a pre-existing property of the entire mtime-based invalidation scheme and applies to every file in the directory, not only stale ones; my change neither widens nor narrows it."
- Likely impact: In the residual cases a valid cache file written by another replica can remain invisible to this replica until some other directory change triggers a rescan. On a write-idle replica that can be a long time. It is a cache-miss availability loss, not data loss.
- Why outside scope: Closing these would require a fundamentally different invalidation scheme. An earlier decision in this project established on evidence that NO stat-based identity signal is complete - in-place writes do not allocate a new inode and preserved timestamps defeat mtime. Requiring completeness here would contradict that decision. The deployment is Linux with fine-grained directory mtime, so the same-tick case is close to unreachable.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## APPENDED EVIDENCE 2026-12-28 (a further case in the same scheme)

Appended by a recordkeeping session on 2026-12-28. Nothing above was deleted, reworded, struck or reordered. No product file, test, header, build, test run or git write of any kind was performed for this append.

A different agent, tracing the same code, reported a further case in which the directory-mtime invalidation scheme does not observe a change. It is recorded here rather than as a new file because it is the same scheme and the same property this record already documents: a change that does not move the directory mtime is invisible to the conditional refresh path. This record already names refresh_if_dir_changed(), already lists a residual where an in-place change does not advance the directory mtime, and already states the consequence as another replica's view staying stale until some other directory change triggers a rescan.

- Supplied verbatim:
  "refresh_if_dir_changed() (lines 618-631) compares the directory mtime: fs::last_write_time(dir, ec) against the member dir_mtime, which refresh() sets to t_scan (the dir mtime read before the scan). Bumping a cache file's mtime does not change the directory mtime, so no conditional refresh fires."
  And, as its stated impact: "a replica that only touches a file (mtime bump, no create/unlink) is invisible to every other replica's conditional refresh path (has_better(), load() line 1037). Only a full-refresh path notices."
- What this adds beyond the four cases above: those four concern a REPLACEMENT or a content change (same-tick equality, delayed or nonstandard directory mtime, size_stream < 0, in-place truncation). This is a purer case - a bare mtime bump with no create, no unlink and no content change at all. It states the same property more plainly: only directory-level operations advance the directory mtime, so a file-level change that leaves the directory entry set alone is invisible.
- Symbols named here that the four cases above do not name: refresh_if_dir_changed() at lines 618-631, has_better(), and load() at line 1037. These are the consuming side of the staleness - the recency comparison that stays stale.
- Deployment framing: the owner runs 4 or more replicas sharing one on-disk prompt cache directory, so this is not a hypothetical multi-replica concern.
- Confidence: CONFIRMED as to the mechanism, by reading. Not executed, not measured on any filesystem. Whether any real code path bumps a cache file's mtime without a create or an unlink is UNKNOWN and was not investigated.
- Why outside scope: as supplied - fixing it would mean either making the writer or janitor refresh ~~unconditional~~ [CORRECTED 2026-12-28: the correct word is CONDITIONAL. The rationale quoted in this same bullet is the rationale for the conditional variant. See CORRECTION 2026-12-28 (in-place strike) at the end of this file.], which was considered and REJECTED in this workstream because a newly created file absent from the index has no read-path identity check and could remain absent indefinitely if its directory-mtime change is never observed; or adding a cheaper change-detection mechanism, which was not requested. The owner has not authorized either.
- Line numbers are point-in-time and UNRELIABLE: tools/server/server-cache-disk.cpp and tests/test-server-component.cpp are both being edited right now by other engineers. Treat 618-631 and 1037 as pointers, not facts. The recorder did not open either file; everything above is transcribed as supplied and attributed.

## CROSS-REFERENCE NOTE 2026-12-28 (a recordkeeping append; nothing above is altered)

Appended by a recordkeeping session on 2026-12-28. Nothing above was deleted, struck, reworded or reordered. No product file, test, header or build file was edited. No build, no test run, no git write of any kind, no network request, no delegation.

Two things, both concerning the appended evidence section above.

1. A separate record now exists for the rejection that this record mentions in passing:
   /home/cdunn/projects/llama.cpp/tech-debt/2026-12-28-conditional-refresh-rejected-read-path-invisibility.md
   It records Phase 4 ITEM 2 - making the refresh() calls in the writer loop and the janitor CONDITIONAL, so they would be skipped when nothing had changed - which was implemented to readiness and then rejected by its own author. That record is the subject-level home for the rejection and its rationale; this record remains the home for the detection limitation. They are different issues, with a different mechanism and a different remedy, and were not merged.

2. A wording discrepancy in the paragraph above, recorded rather than corrected. The "Why outside scope" bullet of that appended section describes the rejected change as "making the writer or janitor refresh unconditional". The rationale quoted in the same sentence - "a newly created file absent from the index has no read-path identity check and could remain absent indefinitely if its directory-mtime change is never observed" - is the rationale for the OPPOSITE change: making the refresh CONDITIONAL. An unconditional refresh on every batch cannot leave a newly created file absent from the index; that absence is the property the conditional variant introduced, and it is what turned the item down. The original sentence is left exactly as written, because prior content is preserved. Read it as "making the writer or janitor refresh conditional", and follow the record named in point 1.


## CORRECTION 2026-12-28 (in-place strike of one inverted word in the appended section above)

Appended by a recordkeeping session on 2026-12-28. One word in the "Why outside scope" bullet of the APPENDED EVIDENCE section above was struck through IN PLACE and carries a [CORRECTED 2026-12-28] pointer. The original word survives inside the strikethrough markers. Nothing else in this file was deleted, reworded, reordered or otherwise altered; the surrounding sentence, including its punctuation, is byte-for-byte as it was. No product file, test, header or build file was edited. No build, no test run, no git write of any kind, no network request, no delegation.

What was inverted: the bullet described the rejected change as "making the writer or janitor refresh unconditional". The correct word is CONDITIONAL. The rationale quoted in that same bullet - a newly created file absent from the index has no read-path identity check and could remain absent indefinitely if its directory-mtime change is never observed - is the rationale for making the refresh conditional. An unconditional refresh on every batch cannot leave a created file absent from the index; that absence is the property the conditional variant introduced, and it is what turned the item down.

Why this is struck here rather than left to the cross-reference note above: this directory is pushed to a public repository. A reader who greps for "conditional refresh" lands on that bullet and would read the inverted word as current, with nothing in that sentence signalling it is wrong. The note in point 2 of the CROSS-REFERENCE NOTE section sits elsewhere in the file and does not protect that reader. Striking in place corrects it at the point of use while preserving the original wording, per the convention used elsewhere in this directory.

Corroborating source, read for this correction and not altered: /home/cdunn/projects/llama.cpp/tech-debt/2026-12-28-conditional-refresh-rejected-read-path-invisibility.md states the rejected change as Phase 4 ITEM 2, "make the refresh() calls in the writer loop and in the janitor CONDITIONAL, so they are skipped when nothing had changed instead of refreshing on every batch", and quotes the author's reason verbatim as the read-path invisibility quoted above. The orchestrator separately confirmed the same inversion from its own instruction history.

Scope of this correction: one word, in one bullet. The cross-reference note above is not retracted; its reading instruction ("read it as making the writer or janitor refresh conditional") was and remains correct. Its statement that the original sentence is "left exactly as written" is now historical - the sentence now carries this in-place strike - and is superseded by this section. The other uses of the word "unconditional" in this file are correct as written and were not touched.
