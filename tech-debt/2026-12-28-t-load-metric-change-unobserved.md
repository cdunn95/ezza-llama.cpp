# the t_load metric semantics change is not observed by any test

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, stat t_load; and tools/server/tests/unit/test_cache_disk.py.
- Confidence: CONFIRMED absence of coverage, per the analyzing lane.
- Observed evidence: Transcribed verbatim.
  Coverage gap: "stats.t_load: no test in this file reads load_seconds_total. CONFIRMED by grepping every get_metric / wait_for_metric call site in test_cache_disk.py; the load-side metrics read are loads_total and load_bytes_total only. The t_load widening is therefore unobserved by this suite. It is a documented gap, not a passing test."
  Semantic change: "stats.t_load now spans an unlocked bulk read plus short lock waits. It is no longer purely time inside the mutex."
- Likely impact: A metric whose meaning widened has no test asserting its behaviour. A regression in the load path's timing instrumentation would not be caught. The value is still reported to operators, so a dashboard reading it changed meaning without any signal.
- Why outside scope: Adding coverage means adding a test assertion, which is not authorized here. Recorded because the project's rule is that a documented gap beats a green test that proves nothing, and this gap would otherwise be invisible.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
