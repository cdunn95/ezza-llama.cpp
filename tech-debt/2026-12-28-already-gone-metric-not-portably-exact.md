# the n_evictions "really unlinked" claim is exact on POSIX but not proven portably

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol remove(), and the n_evictions comment in tools/server/server-common.h.
- Confidence: CONFIRMED for the current platform. The portability gap is the reviewer's observation and was not reproduced.
- Observed evidence: Transcribed verbatim from the independent review.
  "All three victim switches handle already_gone, and P7 still compares only against failed.
   On the current POSIX implementation, no_such_file_or_directory is reported through ec, so the eviction metric is exact there.
   However, remove() ignores the boolean return from fs::remove(). A false return without ec would still be classified as removed. The fully portable metric claim is therefore not proven by the code."
- Likely impact: On Linux the metric means what its comment says. On a platform where fs::remove() can return false without setting ec, the counter would over-count and the comment would be false.
- Why outside scope: The deployment is Linux and the claim holds there. It is a one-line hardening, not a defect in the shipped configuration, and the owner has directed that the current change set proceed rather than absorb further correction cycles.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
