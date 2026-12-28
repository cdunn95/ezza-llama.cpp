# server-kv-permit.cpp may share the one-fd-reused shape

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-kv-permit.cpp
- Confidence: SUSPECTED. Explicitly unverified; recorded as unverified.
- Observed evidence: SUSPECTED, explicitly unverified. A design lane observed raw flock usage on its own descriptors in the same style as server-kv-budget.cpp but did not read it closely enough to confirm the critical-section shape.
- Likely impact: If confirmed: a third instance of the file-lock double-hold defect class.
- Why outside scope: Outside the assignments that surfaced it.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Note: Recorded as unverified; not investigated.
