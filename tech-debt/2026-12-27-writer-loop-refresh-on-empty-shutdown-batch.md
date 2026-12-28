# writer_loop() performs one full refresh() per writer thread for an empty batch at shutdown

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol writer_loop()
- Confidence: confirmed
- Observed evidence: Confirmed. The stopping path falls through the `if (!last)` guard, swaps an empty queue, and refreshes before returning.
- Likely impact: Up to io_threads wasted directory scans, once per process lifetime.
- Why outside scope: Negligible, and the planned scan-avoidance design removes it as a side effect.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
