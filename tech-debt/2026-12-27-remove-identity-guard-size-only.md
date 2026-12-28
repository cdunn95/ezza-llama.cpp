# remove() identity guard is size-only

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: The cache-disk removal path, symbol remove() - the landed size-only identity guard. Path/symbol as named in the assignment; no specific file:line given.
- Confidence: The code admission (the guard is size-only) is confirmed. The value of the (dev, ino) refinement is the lane's opinion and is unverified.
- Observed evidence: Transcribed verbatim from a design lane.
  The landed remove() carries an identity guard that is size-only by its own documented admission: "the index carries no device or inode, the size is the identity available to a removal: a file of another size is a newer commit by another process, it is not ours to remove"
  The lane's observation: "Carrying (dev, ino) would make that guard exact at a cost of one stat per removal, which is rare, not one per scan. That is a better trade than the scan-side version. It is a separate, small, optional improvement to code that just landed, and I raise it as an observation rather than folding it into either section."
  Important context: a senior review separately determined that a size-only compare-then-unlink is UNSOUND in general, because "POSIX has no inode-conditioned unlink() operation" and another process can rename over the name between the stat and the remove. That review led to a different design for the read-error path - suspect marking with writer-side reclamation - which does NOT rely on the size-only guard for correctness.
- Likely impact: Not separately stated in the assignment. Grounded in the quoted material: the size-only guard is imprecise (a removal could match a same-size file that is not the intended commit), and carrying (dev, ino) would make it exact at one stat per removal; but the senior review found correctness does not rest on this guard, so the impact is precision, not correctness.
- Why outside scope: It is an optional improvement to code that just landed, raised as an observation by its own author, and not required for any named deliverable.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorded as: a possible refinement to a guard that is not load-bearing for the defect it was added for.
