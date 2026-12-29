# No configured bound on cache entry count; the default is unbounded

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - the recorder was not supplied with a task identifier or scope statement for this finding. It was reported by an engineer working an active implementation segment on 2026-12-28. Where the supplied text names a neighbouring scope, that context is carried below rather than invented here.
  The supplied scope context is that this is configuration behaviour rather than a defect in the reconciliation path, and it is not part of any named required outcome.
- Affected path / symbol: common/common.h, `cache_disk_max_size_mib`, default `-1`; tools/server/server-context.cpp, disk params setup; tools/server/server-cache-disk.cpp, symbol `janitor()`.
- Confidence: CONFIRMED by reading, as supplied. The recorder did not open any of the three files in this segment.
- Observed evidence: Transcribed as supplied.
  The default `-1` maps to `disk_params.limit_size = 0`, and the eviction pass in `janitor()` runs only `if (evict && limit_size > 0 && occupied > limit_size)`. With `limit_size == 0` that condition is never true, so the eviction pass never runs.
  There is no configured maximum on entry COUNT anywhere. N is bounded only indirectly, by bytes.
- Likely impact: A replica started without `--cache-disk-max-size` never evicts. Entry count grows until the disk fills. The owner's deployment demonstrably sets a limit (65536 MiB observed), so this is a configuration risk rather than an observed failure. No failure has been observed.
- Why outside scope: Configuration behaviour, not a defect in the reconciliation path, and not part of any named required outcome. Changing a default would be a product change.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on the cache size limit, eviction preconditions or entry-count bounds. Searches covered max_size_mib, limit_size, unbounded, "entry count", eviction precondition and janitor(). No existing record covers an unbounded default. The nearest matches are all different symptoms in the same eviction area. 2026-12-27-jobs-pending-size-priced-before-tmp-exists.md concerns jobs_pending_size being priced into occupancy before the tmp file exists, an OVERSTATEMENT in the conservative direction; this record is about the limit never being set at all, which is a different mechanism. 2026-12-27-non-cache-files-unpriced-in-cache-dir.md is an occupancy under-count of a few hundred KB. 2026-12-28-p5-shadows-queue-overflow-eviction-in-cap-tight-configs.md concerns eviction behaviour under a tight cap, which presupposes a cap. A new file was created rather than an append.

Cross-reference: the observed 65536 MiB limit in the owner's deployment is the figure already transcribed in 2026-12-28-disk-prompt-cache-near-limit-with-unobserved-eviction.md.

## ADDENDUM 2026-12-28 - the repository-side mapping is now VERIFIED. The deployment claim is STILL NOT fully verified.

Appended by a recordkeeping session on 2026-12-28. No product file, test, build, cmake, make, ninja, ctest or git write was performed for this addendum, and nothing outside tech-debt/ was touched. Nothing above this section was deleted, reworded, struck through or reordered, and the Status line is unchanged.

### What this addendum changes

Line 12 above asserts that "the owner's deployment demonstrably sets a limit (65536 MiB observed)". That assertion rested on a LOG LINE, and line 8 of this record states in its own words that "the recorder did not open any of the three files in this segment". So at the time it was written the claim was not independently evidenced: it was an inference from observed output to a configuration mechanism nobody had traced.

A read-only verification has now traced that mechanism THROUGH THE REPOSITORY. The claim is therefore BETTER SUPPORTED than when this record was written. It is not, however, verified, and the gap is named below.

### What is now VERIFIED, on the repository side

LINE NUMBERS ARE POINT-IN-TIME AND UNRELIABLE. They were read from a working tree that other engineers were actively editing. The mechanism statements, not the line numbers, are the durable part.

- `LLAMA_PERSISTENT_KV_MB` is bound DIRECTLY in the repository. It is NOT translated by a launcher script. common/arg.cpp around lines 1768-1777 registers an option with an EMPTY CLI argument list and `.set_env("LLAMA_PERSISTENT_KV_MB")`, whose handler assigns `params.cache_disk_max_size_mib`.
- The environment-variable loop in common/arg.cpp around lines 810-832 iterates ALL registered options and NEVER inspects the CLI argument list. So an env-only option with no CLI flag is still processed. This matters because the empty argument list could otherwise be misread as the option being unreachable.
- The value reaches the eviction gate. tools/server/server-context.cpp around line 2094 converts it as `1024ull*1024ull*(cache_disk_max_size_mib < 0 ? 0 : cache_disk_max_size_mib)`, and tools/server/server-cache-disk.cpp gates eviction on `limit_size > 0`.
- Units are MiB, confirmed TWICE: the help text says "in MiB", and the byte conversion above is explicit. 65536 therefore means 64 GiB. There is NO unit mismatch, which removes one way the observed figure could have been misread.
- Nothing else writes `cache_disk_max_size_mib`. There is no later override.

### What is STILL NOT verified, and precisely why

The container's ENVIRONMENT PASSTHROUGH could not be checked. The deployment directory `/home/cdunn/docker/ezza-llama` is OUTSIDE the agent sandbox, and every read of it returned:

    Permission denied: external_directory

Two consequences, both unconfirmed:

1. It is UNCONFIRMED that the container actually RECEIVES the variable. The repository binds it; that says nothing about whether the container environment delivers it into the process.
2. It is UNCONFIRMED that no launcher script passes an explicit `--cache-disk-max-size` that would SHADOW the env var. A CLI flag would take precedence over the environment binding, and the log line alone cannot distinguish the two.

### The resulting status of the claim

THE EVICTION BOUND HOLDS IF THE CONTAINER RECEIVES THE VARIABLE.

That conditional is stated plainly and deliberately. This record is NOT upgraded to "verified". The repository-side half is verified; the deployment-side half is unverified and unverifiable from inside the sandbox. Do not read this addendum as closing the gap, and do not read the original log line as newly discredited - the two together are stronger than the log line was, and weaker than a verified deployment read would be.

### What this addendum does NOT change

The SUBJECT of this record is unchanged and is NOT reopened. There is still no configured bound on entry COUNT. Bytes are bounded; count is not. Every finding above concerns the byte limit, and none of it touches the count question. The DEFERRED status stands.

Recorder's dedup note (2026-12-28, addendum segment): this is an addendum to an existing record, not a new record, and no file was created for it. The cross-reference at the end of this file, to 2026-12-28-disk-prompt-cache-near-limit-with-unobserved-eviction.md, still holds: that record carries the observed 65536 MiB log figure this addendum strengthens. That record was NOT edited, and this addendum makes no claim about it beyond the shared figure.