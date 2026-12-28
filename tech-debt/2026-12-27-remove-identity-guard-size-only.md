~~# remove() identity guard is size-only~~ ANNOTATED 2026-12-28: the title names a state that no longer holds. See "Pointer, added 2026-12-28" at the end of this file.

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
~~- Affected path / symbol: The cache-disk removal path, symbol remove() - the landed size-only identity guard.~~ ANNOTATED 2026-12-28: superseded. See "Pointer, added 2026-12-28" at the end of this file. Path/symbol as named in the assignment; no specific file:line given.
~~- Confidence: The code admission (the guard is size-only) is confirmed.~~ ANNOTATED 2026-12-28: it was confirmed when recorded and no longer describes HEAD. See "Pointer, added 2026-12-28" at the end of this file. The value of the (dev, ino) refinement is the lane's opinion and is unverified.
- Observed evidence: Transcribed verbatim from a design lane.
  The landed remove() carries an identity guard that is size-only by its own documented admission: "the index carries no device or inode, the size is the identity available to a removal: a file of another size is a newer commit by another process, it is not ours to remove"
  ANNOTATED 2026-12-28 - POINTER, not a correction of the quotation above. The quotation was accurate when recorded and is left exactly as written. It no longer describes the code at HEAD. At pinned commit c029cf0d11a595c280a3f62afd1f07e6b1407574 the quoted comment string does not occur anywhere under tools/server/, and remove() at tools/server/server-cache-disk.cpp compares physical identity via same_file_identity() at lines 666, 672, 677, 687 and 714. The refinement this record proposes therefore appears to have landed. Not investigated further here.
  The lane's observation: "Carrying (dev, ino) would make that guard exact at a cost of one stat per removal, which is rare, not one per scan. That is a better trade than the scan-side version. It is a separate, small, optional improvement to code that just landed, and I raise it as an observation rather than folding it into either section."
  Important context: a senior review separately determined that a size-only compare-then-unlink is UNSOUND in general, because "POSIX has no inode-conditioned unlink() operation" and another process can rename over the name between the stat and the remove. That review led to a different design for the read-error path - suspect marking with writer-side reclamation - which does NOT rely on the size-only guard for correctness.
- Likely impact: Not separately stated in the assignment. Grounded in the quoted material: the size-only guard is imprecise (a removal could match a same-size file that is not the intended commit), and carrying (dev, ino) would make it exact at one stat per removal; but the senior review found correctness does not rest on this guard, so the impact is precision, not correctness.
- Why outside scope: It is an optional improvement to code that just landed, raised as an observation by its own author, and not required for any named deliverable.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorded as: a possible refinement to a guard that is not load-bearing for the defect it was added for.

## Pointer, added 2026-12-28

- Date: 2026-12-28
- Status: POINTER ONLY. This record is NOT corrected, NOT withdrawn and NOT re-triaged. Its status remains DEFERRED - requires explicit user dispatch.
- Originating task: the contradiction sweep run alongside the correction of three other records in this directory.
- What was checked: whether this record contradicts any of those three corrections.
- Finding: the comment quoted at line 9 above no longer exists in the code, and the refinement this record proposes appears to have landed already. At pinned commit c029cf0d11a595c280a3f62afd1f07e6b1407574 the string "the index carries no device or inode" does not occur anywhere under tools/server/, and remove() at tools/server/server-cache-disk.cpp compares physical identity via same_file_identity() at lines 666, 672, 677, 687 and 714.
- Confidence: the absence of the string and the presence of the identity comparisons are CONFIRMED by reading the pinned snapshot. Whether the refinement has fully landed, and whether anything from this record remains outstanding, is NOT established and was not investigated.
- Why the record's own lines were left alone: its status, confidence and likely-impact lines describe a deferral decision rather than a code claim, and re-triaging it is not this segment's to do. A user dispatch would be needed to close or restate it.
- Method: read-only. No product file edited, no build, no test, no git write.
