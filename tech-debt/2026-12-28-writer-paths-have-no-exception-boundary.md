# The writer paths have no exception boundary

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Implementation of a dedup-gate fix in the persistent prompt cache, same work as the refresh() fingerprint observation recorded alongside this record.
- Affected path / symbol: tools/server/server-cache-disk.cpp, functions write_job_to_disk() and writer_loop().
- Confidence: CONFIRMED as pre-existing. NOT introduced or widened by the current change set.
- Observed evidence: Confirmed by reading. Neither function contains a try block. An allocating operation inside write_job_to_disk() - path construction, or the prefix_victims vector - would propagate out of the writer thread.
- Likely impact: An exception on the writer thread would terminate the process rather than degrading. Whether that is worse than the alternative is a design question, not established here.
- Why outside scope: Pre-existing, no named requirement depends on it, and adding an exception boundary is a design decision about failure semantics that was not requested.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

No existing record covered this. Checked by component (tools/server/server-cache-disk.cpp, write_job_to_disk(), writer_loop()) and by symptom (absence of a try block, exception propagating off the writer thread, process termination) across all 39 records in this directory. The nearest records address different symptoms: 2026-12-27-retry-loop-shape-persistent-unlink-failure.md is about the retry loop on unlink failure in write_job_to_disk(), and 2026-12-28-read-header-error-classification-residuals.md is about throw sites and error typing in the read and refresh paths.

## ADDENDUM 2026-12-28 - a specific allocation site, and the guard around it IS SAFE

Appended by a recordkeeping session on 2026-12-28 during the design work for the cache-disk change set (defects D1-D4). Nothing above was deleted, reworded, struck or reordered. No product file, test, build, test run or git write of any kind was performed for this append; the recorder did not open the source file. Everything below is transcribed as supplied.

This addendum records a specific allocation site inside the same defect class described above, and - more importantly - records that the cleanup guard around it was VERIFIED SAFE. That second half is recorded because a naive reader would assume the opposite and could "fix" a path that is already correct.

The site: std::set::insert() under g_tmp_inflight_mtx in the in-flight tmp registry, tools/server/server-cache-disk.cpp. std::set::insert() allocates. If it throws bad_alloc, the exception escapes into the writer thread and reaches std::terminate.

The guard is SAFE, verified by the design work:
  - tmp_id_guard::acquire sets held = true BEFORE calling tmp_inflight_add.
  - release() acts only when held.
  - So if insert throws, the destructor calls tmp_inflight_remove(id) on a key that was never inserted, and std::set::erase on a missing key is a no-op.
  - std::set::insert has the strong exception guarantee, so the set is left unmodified by the throw.
  - Therefore the invariant "registered before create" SURVIVES the throw. There is no leak of a stale registry entry and no double-remove.

The consequence is confined to termination, not to corruption. This is the same class as every other allocation in this file - job.tokens_data, entries, the victims vectors - and is recorded here rather than as a separate issue for that reason.

Why it is not fixed here: fixing it means reserving an unbindable set, or replacing it with a non-allocating structure. Both are design changes. It belongs to the writer exception-safety work, which is a separate segment.

Recorder's note: the recorder did not verify which function encloses the registry insert, so this addendum does not assert that it lies inside write_job_to_disk() itself. The enclosing-function question is left to the segment that owns the writer exception-safety work.
