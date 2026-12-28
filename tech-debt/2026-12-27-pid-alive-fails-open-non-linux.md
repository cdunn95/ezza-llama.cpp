# pid_alive_with_starttime fails open on non-Linux

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-kv-budget.cpp and tools/server/server-kv-permit.cpp
- Confidence: confirmed (by reading)
- Observed evidence: Both return true unconditionally when `__linux__` is not defined.
- Likely impact: On those platforms a liveness-based reclaim would never fire. Any future liveness scheme must make the non-Linux branch explicit rather than inherit this. Impact on existing callers is unverified.
- Why outside scope: Neither file is in the current assignment.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
