# refresh_if_dir_changed() returns true even when the refresh it triggers has failed

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Design work on the cache-disk change set, in which a senior review returned four confirmed defects (D1-D4). Those four are being fixed in scope and are NOT debt; this record is incidental material surfaced by that design work. A precise task identifier was not supplied to the recorder.
- Affected path / symbol: tools/server/server-cache-disk.cpp, refresh_if_dir_changed().
- Confidence: CONFIRMED by reading.
- Observed evidence: Transcribed as supplied. It discards the refresh result and returns true unconditionally, so has_better() and load() re-check against a stale index.
- Likely impact: NON-DESTRUCTIVE. A stale index makes those paths miss a match, which costs a cache hit. It CANNOT cause data loss.
- Why outside scope: Deliberately left alone during the current design work, to avoid changing a contract mid-segment.
  General: This is an incidental finding surfaced during the design work for the cache-disk change set (defects D1-D4). It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Note on the fix now becoming available

One of the four fixes under active work changes refresh() to return bool. That makes this site CAPABLE of respecting the result, if a future segment chooses to make it do so. No change is requested here.
