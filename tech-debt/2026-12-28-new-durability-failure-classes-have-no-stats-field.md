# Two new failure classes have no public counter, so they are invisible through the metrics endpoint

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An active implementation segment in this repository, reported 2026-12-28 by an engineer working that segment. The exact task identifier for that segment was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: tools/server/server-common.h, struct server_prompt_cache_disk_stats; and tools/server/server-cache-disk.cpp.
- Confidence: CONFIRMED, as supplied. The recorder did not open either file in this segment.
- Observed evidence: Transcribed as supplied. The stats struct exposes n_saves, n_loads, n_evictions, n_writes_dropped, n_writes_deferred, n_crc_errors, n_writes_dedup, n_files and size. It has NO field for the new directory-fsync failure counter, and none for the io_error read classification. The directory-fsync counter is a private member, so operators cannot see either new failure class through the metrics endpoint.
- Likely impact: An operational failure mode is invisible in production. This partially undercuts the value of the durability work, because a failure an operator cannot observe is a failure that will not be acted on.
- Why outside scope: The fix is in a file no current segment owns. Adding fields to a shared stats struct is an additive product change, not a recording action.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## ADDENDUM 2026-12-28 - CARRIED FORWARD, still unfixed, exact counter names added

Appended by a recordkeeping session on 2026-12-28 during the design work for the cache-disk change set (defects D1-D4). Nothing above was deleted, reworded, struck or reordered. No product file, test, build, test run or git write of any kind was performed for this append.

This item was carried forward as one of two already-known, still-unfixed findings. It remains OPEN. The design work for D1-D4 did not surface a public counter for either class.

Exact identifier added, which the record above did not name: the counter is n_dir_sync_failed. The record above describes it as "the new directory-fsync failure counter" without the field name. Both the n_dir_sync_failed counter and the io_error read classification still have no field in server_prompt_cache_disk_stats.

The blocking reason is unchanged and is the substance of why this is deferred rather than fixed: the public struct server_prompt_cache_disk_stats lives in tools/server/server-common.h, which the cache-disk engineer does not own. The counter therefore cannot be surfaced from where the failure is detected. Surfacing it requires an edit in a file outside that ownership, which is an additive product change and not a recordkeeping act.

No new record was created for this item, because this record already covers it. Creating a second would duplicate it.

Recorder's dedup note (2026-12-28, recording segment): no existing record covers missing public counters for these two failure classes. The nearest matches concern different counters or different components. 2026-12-27-n-evictions-residual-inaccuracies.md notes that n_kept and n_failed are not in server_prompt_cache_disk_stats, but those are eviction counters, not the directory-fsync failure counter or the io_error read classification. 2026-12-28-kv-permit-pool-has-no-positive-observability.md is an observability gap in tools/server/server-kv-permit.cpp, a different component. 2026-12-28-t-load-metric-change-unobserved.md is about test coverage of a metric change, not about a missing field. A new file was created rather than an append.
