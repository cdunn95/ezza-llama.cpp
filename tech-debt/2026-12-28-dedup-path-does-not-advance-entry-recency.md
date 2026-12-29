# The dedup path never advances entry recency, so an actively-written entry can be evicted as the oldest

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An independent senior code trace of the persistent-KV cache-disk dedup path, 2026-12-28. A precise task identifier was not supplied to the recorder and is marked UNKNOWN. The tracer's own bottom line was to DEFER this as a separate change rather than block the identity fix. Not being fixed in scope.
- Affected path / symbol: tools/server/server-cache-disk.cpp, the dedup path inside `write_job_to_disk()`.
  LINE NUMBERS WERE NOT SUPPLIED for this finding, so none are recorded. The mechanism, not a line range, is the durable part.
- Confidence: CONFIRMED by an independent senior code trace. The mechanism was traced, not inferred from symptoms.
- Observed evidence: Transcribed as supplied. The recorder opened no source file and re-derived nothing.
  The mechanism, in the tracer's words:
  - The dedup path never calls `touch()` and never updates `entry.t_used`.
  - Eviction is oldest-first.
  - Successful reads and commits DO update recency. Dedup does not.

  Triggering sequence:
  1. Entry A is the oldest entry and has matching dedup fingerprints.
  2. Repeated writes for A take the dedup path.
  3. A's `t_used` remains unchanged.
  4. Once the tier exceeds the eviction quota, A is evicted despite repeated dedup saves, and re-extracted.
- CLASS: cache-recency and PERFORMANCE defect. NOT file corruption. No healthy snapshot can be destroyed by it. This distinction is load-bearing for prioritisation and is stated plainly so the record is not filed alongside durability defects.
- Likely impact: An entry under active, repeated write load is the one most likely to be evicted, because the writes that prove it is in use are precisely the writes that do not count as use. The cost is re-extraction, paid repeatedly, on the hottest entry in the tier.

## Why this was invisible until now, and why that is not a reason to downgrade it

Dedup requires a previously committed, validated entry with matching name, size and ALL FOUR fingerprints. That precondition could NEVER be met in this deployment, because every write was being rejected by a separate defect - a tmp-identity size comparison - which has now been fixed.

So the dedup path HAS NEVER EXECUTED IN THIS DEPLOYMENT. The identity fix is what made this defect reachable.

This is recorded because it cuts both ways, and both halves matter. It explains the absence of any observed symptom, so nobody should expect historical logs to show it. And it means the defect has zero field history: every quantification below is derived or assumed, never measured. A fix to one gate exposing a latent defect behind it is a recurring shape in this change set, not a one-off.

## Quantification, with the tracer's evidence labels preserved

The labels below are the tracer's, not the recorder's. They are preserved exactly because they mark which figures are established and which are not.

  DERIVED - maximum entry size is `min(limit_size, 1024 * params.ram_mib bytes)`, enforced at two separate rejection points. With the owner's 65536 MiB quota and the header default `ram_mib = 512`, that is a 512 MiB per-entry ceiling.

  DERIVED - `65536 / 512 = 128` maximum-size entries fill 64 GiB; 129 are required to EXCEED it.

  ASSUMED - 512 MiB is the deployed ceiling only if `params.ram_mib` retains its header default. The repository code does not establish the runtime value. NOTE THE DIRECTION OF THIS UNCERTAINTY: a SMALLER ram_mib means smaller entries, which means MORE entries fill 64 GiB, which makes the defect strictly MORE latent. The uncertainty runs in the direction that STRENGTHENS the deferral. A reader who is tempted to treat the ASSUMED figure as load-bearing should note that the assumption failing does not make this worse.

  NOT DETERMINABLE from the repository - whether dedup is common or rare in the owner's workload, whether deduped entries are also the oldest, and whether an over-quota working set oscillates or thrashes. Runtime data required: `n_files`, `size`, `n_writes_dedup` and `n_evictions` over time.

  DERIVED - churn does NOT compound monotonically. Re-extraction produces a fresh commit with a new `t_used`, making that entry newest again. An over-quota working set CAN OSCILLATE. This is recorded against the record's own worst case: the defect does not necessarily produce unbounded churn, and should not be described as thrash without the runtime data above.

## Fix shape: verified but NOT applied

Recorded because the shape was worked out and is easy to get wrong. It is NOT a recommendation and NOT authorised.

  - A single `touch()` call in the dedup path.
  - PLACEMENT MATTERS and is not obvious. The dedup directory-lock scope ENDS before the `if (dedup)` block, so calling `touch()` there does not double-acquire the directory lock. Calling it INSIDE the scope would also not deadlock, because `touch()` acquires only the cache mutex - but that placement avoids a replacement race between validation and the mtime update.
  - It does NOT bypass TTL protection: TTL victim selection independently checks `in_use`.
  - It does NOT weaken eviction: eviction still uses full identity validation. `touch()` changes which entry is SELECTED, not whether a healthy snapshot can be destroyed.

The last two points bound the risk of the shape and are the reason it is not dismissed as dangerous. They do not make it authorised.

- Why outside scope: It is not one of the authorized work items, and the fix changes EVICTION BEHAVIOUR, which is a DESIGN DECISION RESERVED TO THE OWNER rather than a mechanical repair. The senior tracer's own bottom line was to DEFER it as a separate change rather than block the identity fix, and to REASSESS IMMEDIATELY if runtime stats show substantial dedup alongside eviction. That reassessment trigger is the operative condition for revisiting this record: `n_writes_dedup` moving materially alongside `n_evictions` is what would justify reopening it.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Owner decision status

THE OWNER HAS BEEN ASKED WHETHER TO AUTHORIZE THIS. NO DECISION HAS BEEN RECORDED.

The DEFERRED status above therefore means "awaiting an owner decision that has been requested but not given", not "nobody has been asked". Do not read the absence of a decision as a decision against, and do not read this record as authorising the `touch()` call.

## Not to be done from this record

- Do not treat this as file corruption or a durability defect. It is recency and performance.
- Do not apply the `touch()` fix on the strength of this record. The shape is recorded, the decision is not made.
- Do not claim the defect has been observed in the field. It has never executed in this deployment.
- Do not describe the churn as unbounded thrash. The DERIVED note above says it can oscillate.

Recorder's dedup note (2026-12-28, recording segment): checked this directory before creating this file. Searches covered `dedup`, `recency`, `t_used`, `touch`, `LRU`, "eviction order", `oldest`, `dedup_recency`, `write_job_to_disk`, `n_writes_dedup` and `n_evictions`, plus a targeted sweep for any record already stating that dedup fails to advance recency ("dedup.*recency", "recency.*dedup", "never.*touch", "does not.*touch", "no touch"). NO existing record covers this defect. `LRU`, "eviction order" and `dedup_recency` returned zero hits directory-wide. A new file was created rather than an append.

The one same-SYMPTOM neighbour, read in full and rejected as a duplicate:
  - 2026-12-28-t-used-ignores-last-write-time-error-code.md - its Likely impact is "an entry with a failing last_write_time could be evicted as though it were the oldest in the cache", which is the SAME OUTCOME as this defect. But the mechanism is entirely different: that record is about `refresh()` assigning `entry.t_used = file.last_write_time(ec)` while IGNORING the error code, so a failing syscall yields a default timestamp. This record is about the dedup path NEVER UPDATING `t_used` AT ALL, with no syscall failure involved. Different function (`refresh()` versus the dedup path in `write_job_to_disk()`), different cause, different fix. It is cross-referenced here as the nearest symptom match, NOT as coverage.

Other neighbours checked and rejected:
  - 2026-12-28-dedup-gate-infers-content-stability-from-physical-identity.md - the closest in LOCATION, sharing `write_job_to_disk()` and the dedup gate, and it concerns the tmp-identity comparison family. But its subject is the gate inferring CONTENT stability from physical identity, so an in-place same-size change is invisible. That is a correctness question at the gate; this record is about recency bookkeeping AFTER the gate admits a write. The identity defect referenced in "why this was invisible" above is the one that was fixed, and it is a different record's subject.
  - 2026-12-27-prefix-dedup-o-n-under-both-locks.md - dedup in the same file, but about O(N) prefix comparisons under both locks, i.e. latency, not recency.
  - 2026-12-28-stale-skip-residual-cases.md - matches `recency`, but its recency reference is the consuming side of index staleness (`has_better()`), not eviction victim selection.
  - 2026-12-28-new-durability-failure-classes-have-no-stats-field.md - names `n_writes_dedup` as a stats field, which is why the runtime-data requirement above is actionable, but its subject is missing counters for two failure classes.

No fix beyond the shape recorded above is proposed, implied or admissible from this record.