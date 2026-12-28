# no directory fsync after rename, so rename durability is not established

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol write_job_to_disk(), the publication sequence that writes a tmp file, fsyncs it, and renames it into place.
- Confidence: CONFIRMED, as stated by the reviewing lane. The lane performed no further investigation; this is a code-reading conclusion, not a reproduced crash.
- Observed evidence: Transcribed verbatim from a senior review: "CONFIRMED: there is no directory fsync after rename. Thus rename durability after a crash is not established by the current protocol."
- Likely impact: The file content is fsynced before the rename, but the directory entry change is not. After a power loss, a rename that appeared to succeed may not be durable, so a committed snapshot can be lost or reverted. The existing protocol therefore does not establish the durability its atomic-rename design implies.
- Why outside scope: Pre-existing, not introduced by any change in the originating task, and the originating task's brief forbids removing fsync but does not authorize adding directory fsyncs. Changing the durability protocol is a behavior decision for the owner. Recorded so the gap is not lost.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Note on scope: a separate lane reviewing write amplification considered reducing or grouping fsync frequency and rejected it, stating that "skipping pre-rename file fsync can expose zero or partial data after a crash despite rename" and that "weakening durability conflicts with the crash-recovery objective." So the existing fsync placement is deliberate; this record is about a MISSING fsync, not about the existing ones being wrong. Do not conflate the two.
