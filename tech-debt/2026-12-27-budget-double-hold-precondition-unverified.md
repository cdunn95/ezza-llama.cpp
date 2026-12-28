# The budget double-hold reachability precondition is unverified against production config

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: Not explicitly specified. The finding concerns the persistent-KV budget object and the LLAMA_PERSISTENT_KV_RAM_MB configuration.
- Confidence: The code paths are confirmed; the production precondition is SUSPECTED.
- Observed evidence: A design lane confirmed in code that `try_acquire` is called from two provably distinct threads - one on a serving thread, one on a spawned writer thread - but did not confirm the production setting. The budget object is null unless LLAMA_PERSISTENT_KV_RAM_MB is set.
- Likely impact: If the variable is set in production, the budget double-hold is live TODAY at io_threads = 1, which upgrades this from latent to active.
- Why outside scope: Confirming it needs the deployed configuration, which is not reachable from this host.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
