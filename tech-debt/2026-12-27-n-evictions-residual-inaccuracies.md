# n_evictions and related counters carry residual inaccuracies

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: Disk-cache eviction accounting: the n_evictions / n_kept / n_failed counters, remove() success classification, and the server_prompt_cache_disk_stats struct (server-common.h). Path/symbol named in the lane's quotes; no specific file:line separately given.
- Confidence: confirmed by code reading, per the lane.
- Observed evidence: Transcribed verbatim from a design lane that reviewed the landed code.
  1. "An unlink that fails with ENOENT - another replica got there first - is classified removed and counted. remove() deliberately treats that as success for logging purposes ('a file another process removed first is not an error'), which is right for the log line and slightly wrong for the counter. If accuracy is wanted, distinguish it. Low priority."
  2. "TTL removals are not counted at all, and neither are suspect reclaims. Pre-existing and consistent with the name n_evictions, so I am leaving it."
  3. "n_kept and n_failed are local to the pass and surface only as one summary line; they are not in server_prompt_cache_disk_stats. If the owner wants the kept/failed split observable, that is an additive change to the stats struct, not a correction."
  Metric discontinuity, verbatim: "Against the pre-Phase-2 baseline (stats.n_evictions += victims_evict.size();), the same run now reports a lower number whenever any victim is kept or fails. Any dashboard, alert threshold or test that encodes the old number will read a regression that is not one."
- Likely impact: Per the lane's discontinuity note, the same run reports a lower number whenever any victim is kept or fails, so any dashboard, alert threshold or test that encodes the old number reads a regression that is not one. Metric-accuracy concern, not a product defect.
- Why outside scope: These are metric-accuracy observations, not product defects. Adding fields to server_prompt_cache_disk_stats would expand scope into server-common.h, which is shared and outside the current patch ownership.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
