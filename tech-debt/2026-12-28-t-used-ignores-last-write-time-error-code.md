# entry.t_used is assigned from last_write_time() without checking the error code

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Design work on the cache-disk change set, in which a senior review returned four confirmed defects (D1-D4). Those four are being fixed in scope and are NOT debt; this record is incidental material surfaced by that design work. A precise task identifier was not supplied to the recorder.
- Affected path / symbol: tools/server/server-cache-disk.cpp, inside refresh().
- Confidence: CONFIRMED by reading.
- Observed evidence: Transcribed as supplied. entry.t_used = file.last_write_time(ec) ignores ec. On failure t_used receives a default timestamp, making the entry look maximally old to the TTL pass and to the sort.
- Likely impact: An entry with a failing last_write_time could be evicted as though it were the oldest in the cache.
- Why outside scope: PRE-EXISTING. Not introduced by the temp-file ownership segment. Low impact.
  General: This is an incidental finding surfaced during the design work for the cache-disk change set (defects D1-D4). It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
