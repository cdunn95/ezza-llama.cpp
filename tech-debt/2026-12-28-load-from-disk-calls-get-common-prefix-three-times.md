# server_prompt_cache::load_from_disk() calls get_common_prefix() three times

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - the recorder was not supplied with a task identifier or scope statement for this finding. It was reported by an engineer working an active implementation segment on 2026-12-28. Where the supplied text names a neighbouring scope, that context is carried below rather than invented here.
  The supplied scope context is that this is a different class from the one studied.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol `server_prompt_cache::load_from_disk()`. Three call sites in one function, on the RAM cache class rather than the disk index.
- Confidence: CONFIRMED as a code fact, by reading, as supplied. COST NOT ASSESSED - no figure is given and none is estimated here. The recorder did not open the file in this segment.
- Observed evidence: Transcribed as supplied. Three call sites in one function, on the RAM cache class rather than the disk index.
- Likely impact: UNKNOWN, as supplied. Possibly relevant if this is also on the inference path. Whether `load_from_disk()` is on the inference path was not established in this segment and is not assumed either way.
- Why outside scope: A different class from the one studied.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on get_common_prefix call counts or on load_from_disk(). Searches covered load_from_disk, "three times", "call site" and get_common_prefix. No existing record covers a triple call in one function. Two records mention `get_common_prefix()` and neither is this finding: 2026-12-27-prefix-dedup-o-n-under-both-locks.md is about the dedup loop's complexity and lock attribution and received a correction addendum in this same segment; 2026-12-28-name-index-refresh-lookup-deferred.md is about the quadratic lookup in refresh(). Neither concerns how many times load_from_disk() invokes the helper. A new file was created rather than an append.

Explicit unknown carried: the cost. The supplied confidence line says the code fact is confirmed and the cost is not assessed, and this record does not upgrade that.