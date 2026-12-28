# The index retains the full token vector for every entry

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.h, `server_prompt_cache_disk_entry::tokens`
- Confidence: confirmed
- Observed evidence: Confirmed. A `server_tokens` is moved in from the header by refresh() and retained for the process lifetime.
- Likely impact: RAM grows linearly with the cached prompt count, roughly 4 bytes per token plus overhead. A prefix-hash-only representation would cut it substantially.
- Why outside scope: A large representation change with no confirmed defect behind it. Section 11.2's "token metadata" requirement concerns access, which the planned index design satisfies.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
