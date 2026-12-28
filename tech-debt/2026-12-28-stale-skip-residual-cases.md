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
- Why outside scope: as supplied - fixing it would mean either making the writer or janitor refresh unconditional, which was considered and REJECTED in this workstream because a newly created file absent from the index has no read-path identity check and could remain absent indefinitely if its directory-mtime change is never observed; or adding a cheaper change-detection mechanism, which was not requested. The owner has not authorized either.
- Line numbers are point-in-time and UNRELIABLE: tools/server/server-cache-disk.cpp and tests/test-server-component.cpp are both being edited right now by other engineers. Treat 618-631 and 1037 as pointers, not facts. The recorder did not open either file; everything above is transcribed as supplied and attributed.
