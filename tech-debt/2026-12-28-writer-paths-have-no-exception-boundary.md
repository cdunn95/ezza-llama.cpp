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
