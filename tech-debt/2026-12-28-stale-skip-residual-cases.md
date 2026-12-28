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
