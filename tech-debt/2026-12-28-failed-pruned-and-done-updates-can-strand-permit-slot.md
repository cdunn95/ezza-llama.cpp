# Failed PRUNED updates and sequential failed DONE updates can strand a permit slot

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - the recorder was not supplied with a task identifier or scope statement for this finding. It was reported by an engineer working an active implementation segment on 2026-12-28. Where the supplied text names a neighbouring scope, that context is carried below rather than invented here.
  The supplied scope context is that this requires a subsystem redesign exceeding the authorized architectural boundary, and was escalated to the owner as a decision rather than patched.
- Affected path / symbol: tools/server/server-kv-permit.cpp. Error paths in `do_acquire()`, and the single release marker written by the release path.
- Confidence: CONFIRMED. Root cause established by the implementing senior and confirmed by the reviewer, per the supplied evidence. The recorder did not open the file in this segment.
- Observed evidence: Transcribed as supplied.
  Nearly every error path in `do_acquire()` terminates in a best-effort `PRUNED` write that can fail and leave a live pending record. The enumerated paths are: shutdown/abort, incomplete head, second mutex `try_lock` failure, invalid held ticket or lock fd, and fatal `flock` error.
  Separately, the single release marker has a sequential-failure window: release ticket A stores marker A and its DONE fails; ticket B is acquired and released, marker B overwrites marker A, DONE B fails; A remains pending but no longer matches the sole marker, so later scans treat A as live and the slot blocks.
  Root cause, established by the implementing senior and confirmed by the reviewer: the ticket file is the FIFO admission authority while `flock` is the ownership authority, and every reconciliation path between them is a place to leak state. The current fixed shared table cannot hold an unbounded waiter FIFO, so a real fix needs one atomically-updated shared state authoritative for both.
- Likely impact: A broken filesystem can strand a permit slot indefinitely, requiring operator intervention to clear. The failure is not self-healing.
- Why outside scope: Requires a subsystem redesign that exceeds the authorized architectural boundary. Escalated to the owner as a decision, not patched. No local fix is authorised at the recording stage.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on permit-slot stranding, PRUNED writes or release-marker races. Searches covered PRUNED, DONE, "strand", permit slot and release marker. No existing record covers it. The nearest matches are the two permit records noted below the companion record 2026-12-28-ticket-close-time-write-errors-reported-as-success.md, and neither describes a stranded slot or a dual-authority reconciliation defect. This is a distinct and larger finding than either, and distinct from the close-time reporting gap, so a new file was created rather than an append.

Note on the escalated nature of this record: the root cause statement above names a design requirement - one atomically-updated shared state authoritative for both admission and ownership. That is carried here as the supplied root cause, not as a proposed solution. No implementation plan is recorded.