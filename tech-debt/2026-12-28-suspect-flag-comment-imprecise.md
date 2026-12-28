# the suspect-flag comment says "a read of this file failed" but a stale read does not set the flag

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.h, the comment on the suspect field around line 99-101.
- Confidence: CONFIRMED as loose rather than false. The engineer classified it accurate-but-loose and judged it not worth a change; the orchestrator concurred.
- Observed evidence: Transcribed verbatim from the implementing engineer.
  The comment: "// a read of this file failed and the file was not removed: the read path holds no directory lock, so it cannot unlink safely. find() skips a suspect entry and the writer reclaims the file at its next janitor pass, under a directory lock it already holds"
  Engineer's verification: "Every clause verifies: find() skips suspect at :793, the janitor collects suspects at :1110 and :1210, and the removal loops run under the directory lock (:1215-1248). The only looseness is 'a read of this file failed' - a stale read also did not complete, yet does not set the flag. I would not spend a change on it, but it is the same wording trap as FINDING 2."
- Likely impact: A reader could infer that any incomplete read quarantines the file. It does not - only a broken read does. A stale read means the index is behind, not that the file is bad.
- Why outside scope: Judged not worth a change by both the author and the orchestrator. It is imprecise rather than wrong, and every substantive clause in the comment verifies against the code.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
