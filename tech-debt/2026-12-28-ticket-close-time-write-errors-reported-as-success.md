# Ticket close-time write errors are reported as success

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - the recorder was not supplied with a task identifier or scope statement for this finding. It was reported by an engineer working an active implementation segment on 2026-12-28. Where the supplied text names a neighbouring scope, that context is carried below rather than invented here.
  The supplied scope context is that treating the close-time error as a failure without safe rollback semantics could create another leaked ticket, and proper handling requires explicit fsync and rollback design.
- Affected path / symbol: tools/server/server-kv-permit.cpp, symbol `close_ticket_fd()`.
- Confidence: CONFIRMED. Stated in the supplied evidence as confirmed independently by the implementing engineer and by the code reviewer, two parties. The recorder did not open the file in this segment.
- Observed evidence: Transcribed as supplied.
  `close_ticket_fd()` logs a close failure only. A delayed write error surfaced at close time is therefore still reported as success by the append path. The error is visible in the log but not propagated to the caller.
- Likely impact: A delayed write error is not detected by the caller, which is the same defect class the wider programme exists to remove. This is a reporting-correctness gap rather than a data-corruption claim: the bytes may or may not have landed, and nothing distinguishes those cases at the call site.
- Why outside scope: Treating it as failure without safe rollback semantics could create another leaked ticket. Proper handling requires explicit fsync and rollback design, which is an architectural decision rather than a recording-stage fix.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on ticket close or write-error reporting in the permit subsystem. Searches covered close_ticket_fd, "reported as success", delayed write error and close-time failure. No existing record covers it. Two permit records exist and neither is this symptom: 2026-12-27-kv-permit-possible-one-fd-reuse.md is SUSPECTED and about raw flock usage on reused descriptors in the same style as server-kv-budget.cpp; 2026-12-28-kv-permit-pool-has-no-positive-observability.md is about the absence of a positive observability signal for the pool. This record is about an error being logged but not propagated. A new file was created rather than an append.

Companion record filed in the same segment: 2026-12-28-failed-pruned-and-done-updates-can-strand-permit-slot.md covers the related but distinct case where a FAILED PRUNED or sequential failed DONE update strands a permit slot. That one is a stranded-state defect; this one is a mis-reported-result defect in the same file.