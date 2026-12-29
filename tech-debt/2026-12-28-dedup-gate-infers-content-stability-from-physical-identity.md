# The dedup gate infers content stability from physical identity, so an in-place same-size change is invisible

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - the recorder was not supplied with a task identifier or scope statement for this finding. It was reported by an engineer working an active implementation segment on 2026-12-28. Where the supplied text names a neighbouring scope, that context is carried below rather than invented here.
  The supplied scope context is that closing it requires a full-payload reread at the gate, which is gated behind a measurement nobody has taken, and that it was escalated.
- Affected path / symbol: tools/server/server-cache-disk.cpp, the dedup gate inside `write_job_to_disk()`, and `same_file_identity()`.
- Confidence: CONFIRMED by reading, as supplied. Every central mechanism is stated as present in HEAD. The recorder did not open the file in this segment.
- Observed evidence: Transcribed as supplied.
  The gate is two-stage. Under the cache mutex it compares five fingerprint fields plus size. Under the directory lock it re-stats and compares physical identity via `same_file_identity()`, which compares exactly size, device and inode. It has no content component and no timestamp component. An in-place, same-size, same-inode content change is therefore invisible, and the corrective write is suppressed.
  Compounding it: `refresh()` copies all six `fp_*`/`validated` fields forward from the known entry and `continue`s before `read_header()`, so the content assertion is propagated indefinitely without re-reading the payload.

  IMPORTANT LIMITS, recorded as supplied:
  - The CRC backstop prevents serving corrupt state. Every read path validates the token, main, draft-state and checkpoint CRCs before it can return ok. A CRC failure returns false, marks the entry suspect and reclaims it. No path returns state from a file whose CRCs failed.
  - Not reachable in-process. Every legitimate write renames a tmp file over the destination, which changes the inode, so `same_file_identity()` fails and the gate does not fire. Partial writes land in the tmp, never in the published path. A crash between rename and index update is self-healing because the identity mismatch forces `read_header()`.
  - Reachable only via in-place modification from outside the cache protocol: operator action, restore or backup tool, filesystem repair, or storage corruption such as a flipped sector.
  - Net realised damage: one suppressed corrective write, one failed load, one lost cache entry, and a recompute. Self-healing.
- Likely impact: Bounded and self-healing, but it defers repair by one cycle. The supplied limits above bound this further: not reachable in-process, and no corrupt state can be served.
- Why outside scope: Closing it requires a full-payload reread at the gate, which is gated behind a measurement nobody has taken. A cheaper alternative - recording validation-time mtime and comparing it - trades directly against write amplification, which is what dedup exists to prevent. Escalated. The recorder records neither option as a recommendation.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on the dedup gate's content assurance. Searches covered "dedup gate", same_file_identity, "physical identity", in-place modification and "no content component". No existing record covers the gate's inference from physical identity.

Two existing records are adjacent and were read before deciding, and neither covers this:
  - 2026-12-28-refresh-indexes-fingerprints-it-never-reads.md covers the refresh() half of the evidence above - the fingerprints being indexed without being read. Its own annotation states that "the gate now confirms any dedup candidate against the file itself before skipping the write, so it no longer relies on these fingerprints being true." Read against this record, those two statements are consistent rather than contradictory, PROVIDED "confirms against the file itself" is read as the identity re-stat under the directory lock. This record supplies that the re-stat covers only size, device and inode, with no content component. The recorder records that reading as its own reconciliation of the two supplied texts; it is not established by inspection and was not verified against the file.
  - 2026-12-28-is-committed-depends-on-post-rename-stat.md is about the `validated` flag depending on a post-rename stat() succeeding. Different mechanism, different direction.

A new file was created rather than an append, because the subject here is the gate's inference rule and its reachability limits, which is not what either existing record is about.