# pid_alive() resolves pids in the local pid namespace only

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Design work on the cache-disk change set, in which a senior review returned four confirmed defects (D1-D4). Those four are being fixed in scope and are NOT debt; this record is incidental material surfaced by that design work. A precise task identifier was not supplied to the recorder.
- Affected path / symbol: tools/server/server-cache-disk.cpp, pid_alive().
- Confidence: SUSPECTED. Not reproduced, not observed. Recorded as suspected, NOT confirmed.
- Observed evidence: Transcribed as supplied.
  - The sweep's attribution proof for foreign tmp files is "this pid is dead". That resolves pids in the LOCAL pid namespace.
  - If replicas run in separate containers or pid namespaces over a SHARED cache directory, a live writer's pid can resolve as dead and its tmp be reclaimed.
  - This is the one scenario in which the sweep's attribution proof is unsound.
- Likely impact: A live writer's tmp file reclaimed by another replica, causing a write to land in an unlinked inode.
- Why outside scope: It depends on the deployment topology, which is UNKNOWN. It is a configuration and topology question rather than a code defect, and no named requirement depends on it.
  General: This is an incidental finding surfaced during the design work for the cache-disk change set (defects D1-D4). It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Critical qualifier on the directory lock, recorded exactly as supplied

The directory lock DOES NOT protect against this, because flock over NFS is unreliable too. So removing the lock - which is one of the four fixes under active work - NEITHER CREATES NOR WORSENS this exposure.

This qualifier matters because the obvious reading is that a lock protects the sweep. It does not, in this scenario. A future reader should not treat lock removal as the cause of this exposure.
