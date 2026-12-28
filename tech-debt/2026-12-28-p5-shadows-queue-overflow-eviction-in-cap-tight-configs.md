# P5 shadows the queue-overflow eviction loop in configurations where the shared cap is the tighter bound. It does not remove it.

Previous title, superseded 2026-12-28 (struck, not removed - see the ANSWERED 2026-12-28 section below): ~~P5 moves the budget claim ahead of the queue-overflow loop, which that loop may now never run~~

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol save(), and tools/server/server-kv-budget.cpp, symbol try_acquire().
- Confidence: CONFIRMED for the mechanism and the unreachability in that specific configuration, per the analyzing lane. ~~Whether the loop is unreachable in ALL configurations is UNVERIFIED - the implementing engineer has been asked and has not yet answered.~~ ANSWERED 2026-12-28: it is not unreachable in all configurations; it is shadowed only where the shared cap is the tighter bound, and is fully reachable otherwise. See the ANSWERED 2026-12-28 section below for the verbatim response.
- Observed evidence: Transcribed verbatim from an independent read-only analysis of the test suite.
  Initial observation: "The queue-overflow eviction loop it was written to exercise is now unreachable in this configuration: the global budget denies the job before the queue can fill."
  Mechanism: "P5 moved budget->try_acquire(job_mib) to run BEFORE std::lock_guard<std::mutex> lk(mutex). The job size is rounded up to whole MiB: (job.size_file + 1MiB - 1) / 1MiB, so a 1.1 MiB state claims 2 MiB. The cap comparison in server_kv_budget::try_acquire is if (used + mib > cap) { ...; n_denied_++; return claim{0}; }."
  Consequence for the test: "But the queue-overflow eviction loop it was written to exercise is now unreachable in this configuration... The test still passes and still guards something real (a denied save does not wedge later saves of the same prompt, because the identity is never taken), but it no longer measures per-process queue overflow."
  Affected test: tools/server/tests/unit/test_cache_disk.py, test_cache_disk_queue_eviction_still_savable. It sets LLAMA_PERSISTENT_KV_RAM_MB=2 and its comment says the states "do not fit the 2 MiB staging budget together, the oldest job is evicted".
- Likely impact: A test passes while no longer exercising the path its comment describes. ~~Separately, if the loop is unreachable in practice, the queue-overflow eviction code in save() is dead and the per-process queue bound is not enforced the way the code suggests.~~ Corrected 2026-12-28: the loop is shadowed in cap-tight configurations and fully reachable otherwise; the test's stated mechanism is no longer exercised by that test.
- Why outside scope: The test stays green and the production behaviour of denying a save earlier is not a defect. Restoring the coverage would require changing a test the owner has not authorized us to change, and the standing rule is that assertions are never relaxed or restructured to force a result. Recorded so the coverage loss is visible rather than mistaken for continued coverage.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## ANSWERED 2026-12-28

The implementing engineer has answered the question that was left UNVERIFIED above (struck in the Confidence field). Verbatim:

- "It is not unreachable. It is shadowed only in configurations where the shared cap is the tighter bound."
- Mechanism: "The loop is bounded by the *per-process* budget ram_budget = 1024*1024*params.ram_mib, while P5's try_acquire is bounded by the *shared* cap params.global_ram_mib."
- Configuration evidence: "server-context.cpp:2098 sets it only when LLAMA_PERSISTENT_KV_RAM_MB is set. The Python suite never sets that variable (grep over tools/server/tests/ returns nothing), so there budget == nullptr, save()'s claim block is skipped entirely, and the overflow loop is the only bound - fully reachable."
- When it does go dead: "It goes dead only when LLAMA_PERSISTENT_KV_RAM_MB is set at or below ram_mib (times live replicas), which is the 2 MiB example you quoted. The loop is still correct and still needed; P5 did not make it wrong, only potentially shadowed."

What stands and what is corrected:
- Stands: the test-coverage observation. test_cache_disk_queue_eviction_still_savable no longer exercises the queue-overflow eviction loop it was written for. That part of the finding is unchanged.
- Corrected: the "unreachable in all configurations" framing. The loop is shadowed only in cap-tight configurations and is fully reachable otherwise. The title and the likely-impact field were updated accordingly; the superseded text is struck above, not removed.
