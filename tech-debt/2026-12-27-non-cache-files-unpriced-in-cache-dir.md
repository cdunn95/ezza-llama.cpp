# Non-cache files in the cache directory are never priced into occupancy

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol refresh(); also tools/server/server-kv-budget.cpp, which does `std::string coord = dir + "/.kv-budget";` creating `lock` and `table` inside the cache directory
- Confidence: confirmed
- Observed evidence: Confirmed. `.lock` and the `.kv-budget/` tree are enumerated by refresh() and rejected by is_file_name(), so they are never added to occupancy.
- Likely impact: Occupancy under-count of a few hundred KB at most.
- Why outside scope: Negligible against limit_size, and pricing them needs a policy for which non-cache files count.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
