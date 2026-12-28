# read-path directory I/O and corrupt-file removal happen without the directory lock

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbols refresh() and refresh_if_dir_changed(), reached from load().
- Confidence: CONFIRMED as pre-existing at HEAD, per the engineer, who verified against git show HEAD. This is a code-reading conclusion.
- Observed evidence: Transcribed verbatim from the implementing engineer's incidental findings: "Directory I/O without the directory lock on the read path. refresh() can fs::remove a corrupt file, and refresh_if_dir_changed() calls it, when reached from load(). Pre-existing at HEAD, confirmed by git show HEAD."
- Likely impact: The read path removes files while holding no cross-process exclusion, so it can race another replica's publication or eviction. The engineer classified this as pre-existing and outside the patch set rather than a regression it introduced.
- Why outside scope: Pre-existing at HEAD and explicitly not introduced by the authorized patches. It falls under the Section 11 index-reconciliation work, which is a separate later phase and not yet authorized for implementation. Recorded so it is not lost between phases.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Note on scope: a separate senior review determined that compare-then-unlink on the read path is UNSOUND in general, because POSIX has no inode-conditioned unlink and another process can rename over the name between the stat and the remove. That review led the authorized work to use suspect marking with writer-side reclamation for the READ-ERROR path instead. This record is about a DIFFERENT removal site - corrupt-file cleanup inside refresh() - which that design did not cover. Do not conflate the two, and do not assume this record is already fixed by the suspect mechanism.
