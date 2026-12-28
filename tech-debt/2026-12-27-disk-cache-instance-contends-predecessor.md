# A new disk cache instance can contend with its own predecessor

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.h, near the comment "the disk cache, which is rebuilt on every load"
- Confidence: suspected (inferred, not reproduced)
- Observed evidence: INFERRED, not reproduced. A new `server_prompt_cache_disk` constructs its own `common_file_lock` over the same `.lock` path while a predecessor may still be draining. Different objects mean different open file descriptions, and flock does exclude between independent OFDs within one process, so this is NOT the double-hold defect.
- Likely impact: Potential startup stall on model reload.
- Why outside scope: It is not one of the two designs it surfaced from, and it was not reproduced.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
