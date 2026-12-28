# jobs_pending_size is priced against the disk limit before any tmp file exists

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol janitor(), the lines `size_t occupied = jobs_pending_size + writing_size;` under the comment "pending and in-flight writes hold disk too: their tmp files are on disk before the commit"
- Confidence: confirmed
- Observed evidence: Confirmed by reading. The tmp file is created inside `write_job_to_disk()`, which runs AFTER `jobs.swap(jobs_pending)`. The comment is true of the batch, not of the queue.
- Likely impact: Disk occupancy overstated by the staged-but-unwritten bytes, so eviction fires slightly early. Conservative direction.
- Why outside scope: Section 12.2 governs eviction cost and correctness. Removing a protective margin is a behavior decision for the owner.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
