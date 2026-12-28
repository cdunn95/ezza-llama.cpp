# retry-loop shape on persistent unlink failure in write_job_to_disk()

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol write_job_to_disk().
- Confidence: CONFIRMED as pre-existing and unchanged, per the implementing engineer. The loop shape itself is described by two lanes independently.
- Observed evidence: Transcribed verbatim from the implementing engineer: "Retry-loop shape on persistent unlink failure in write_job_to_disk() - pre-existing at baseline (HEAD cpp:1276-1296 region), unchanged by me." Corroborating observation from a separate design lane, verbatim: "either ordering has the same retry-loop shape on persistent unlink failure - the file is re-indexed, re-selected, re-failed. That is true of the code at HEAD today, so you are not introducing it."
- Likely impact: If an unlink fails persistently for a reason other than ENOENT - for example EACCES or EIO - the file is re-indexed by the next refresh(), re-selected as a victim, and the unlink is attempted again. That is a repeating failure loop rather than a one-shot error. The direction is wasted work and log noise; both lanes treated it as bounded rather than fatal.
- Why outside scope: Pre-existing at HEAD, explicitly unchanged by the authorized patches, and neither lane was assigned to fix it. Note that ENOENT specifically is benign and already treated as success elsewhere; this record is about persistent non-ENOENT failure.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
