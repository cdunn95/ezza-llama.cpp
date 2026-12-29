# TMP_MAX_AGE_US now under-charges a live slow writer, so the size limit does not see its disk

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - the recorder was not supplied with a task identifier or scope statement for this finding. It was reported by an engineer working an active implementation segment on 2026-12-28. Where the supplied text names a neighbouring scope, that context is carried below rather than invented here.
  The supplied scope context is that this is an accounting nuance and not one of the eight outcomes that the temp-file ownership segment was scoped to deliver.
- Affected path / symbol: tools/server/server-cache-disk.cpp, the `occupied` accounting inside `janitor()`, specifically the TMP_MAX_AGE_US exclusion.
- Confidence: CONFIRMED by reading for the mechanism. Impact SUSPECTED, as supplied. The recorder did not open the file in this segment.
- Observed evidence: Transcribed as supplied.
  The janitor's `occupied` total still skips tmp files older than 10 s. Before the temp-file ownership segment such a file was deleted by `refresh()`; it is now kept. So a write that legitimately takes longer than 10 s holds disk that the size limit does not see. Bounded by the writer-thread count.
- Likely impact: The size limit silently under-counts live slow writers. The bound is the writer-thread count, so the exposure is limited rather than unbounded. No magnitude is claimed; it was not measured.
- Why outside scope: An accounting nuance, and not one of the eight outcomes that segment was scoped to deliver.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on tmp-file age accounting in janitor(). Searches covered TMP_MAX_AGE, tmp age, occupied, and "under-charge". No existing record covers this. The nearest match is the closest neighbour and points in the OPPOSITE direction. 2026-12-27-jobs-pending-size-priced-before-tmp-exists.md records that jobs_pending_size is priced into occupancy before any tmp file exists, which OVERSTATES occupancy and makes eviction fire slightly early; that record is explicitly conservative in direction. This record is an UNDER-count of live slow writers, a different mechanism and the opposite direction. They are not the same finding and neither supersedes the other. 2026-12-27-non-cache-files-unpriced-in-cache-dir.md is also an under-count but concerns .lock and .kv-budget files, not aged tmp files. A new file was created rather than an append.