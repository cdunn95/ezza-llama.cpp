# The refresh()-local index design, recorded as an available option

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - the recorder was not supplied with a task identifier or scope statement for this finding. It was reported by an engineer working an active implementation segment on 2026-12-28. Where the supplied text names a neighbouring scope, that context is carried below rather than invented here.
  The supplied scope context is that it is deprioritised on measured evidence and should be held until the disk cache file count shows N in the hundreds or higher.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol `refresh()`.
- Confidence: CONFIRMED by reading, as supplied. NO FIGURE IN THIS RECORD IS MEASURED, as supplied. The recorder did not open the file in this segment.
- Observed evidence: Transcribed as supplied.
  The reconciliation cost in `refresh()` is quadratic. Phase 1 does a linear scan containing a linear `find_if` plus erase over `known`. Phase 2 does a linear scan containing two linear lookups over `merged`, which does not drain.
  A `refresh()`-LOCAL `unordered_map` built from the existing temporary lists would remove both terms with no cross-cutting invariant, because the maps do not outlive the call.
  A member-level index would have to stay atomic with six mutation sites and is explicitly NOT recommended.
  Implementation risk to record: phase 1 matches on name AND identity. A name-keyed map must look up by name and then still evaluate `same_file_identity`, leaving a mismatch in place, or it silently flips `changed`.
  Priority evidence: at the owner's measured N of roughly 55-56 the quadratic term is a MINORITY of refresh cost, because the scan already performs on the order of 150-170 `open`/`stat` syscalls whose per-unit cost is far larger. The segment was closed with no implementation.
- Likely impact: Would shave a fraction of a few milliseconds off a background path. No measurement supports a number and none is claimed.
- Why outside scope: Deprioritised on measured evidence. Hold until `llamacpp:prompt_cache_disk_files` shows N in the hundreds or higher.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on a refresh()-local index design. Searches covered "refresh()-local", unordered_map, "available option" and local index. No existing record covers this design.

This is deliberately a NEW file rather than an append to 2026-12-28-name-index-refresh-lookup-deferred.md, which is the record of the member-level index that was scoped and deferred. The supplied instruction states the design recorded here is deliberately SMALLER than the member-level index that record contemplated - a refresh()-local map, which does not touch the mutation paths - and directs that it be recorded separately. That record received a correction addendum in this same segment establishing that its "N is unknown" premise is now false; the design option itself is new content, so both were written.

Two internal tensions in the supplied text, recorded plainly rather than resolved:
  - The Confidence line says no figure in the record is measured, while the Priority evidence line describes N of roughly 55-56 as "the owner's measured N". The recorder records both as supplied and does not reconcile them. The most likely reading, offered by the recorder and NOT established here, is that N itself is measured from production logs while the cost attribution - quadratic term a minority, 150-170 syscalls - is derived rather than measured.
  - The Likely impact says "a fraction of a few milliseconds" while Confidence says nothing is measured. Neither figure is treated as a measurement in this record.

The syscall count of 150-170 is carried as supplied. It is consistent with the N of 55-56 in the sense that a per-entry scan over roughly 55 entries plus other enumerated files lands in that range, but the recorder did not verify that arithmetic and it should not be relied on.