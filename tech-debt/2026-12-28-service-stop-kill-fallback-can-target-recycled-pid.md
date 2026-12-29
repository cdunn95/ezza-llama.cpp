# A stale service lock file can drive service_stop to kill an unrelated pid

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An active implementation segment in this repository, reported 2026-12-28 by an engineer working that segment. The exact task identifier for that segment was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: app/service.cpp, symbol service_stop, the kill fallback after the 300-iteration wait loop.
- Confidence: SUSPECTED. The control flow was traced but no reproduction was constructed. Do not read this record as confirmed.
- Observed evidence: Transcribed as supplied. The path requires the lock-file reader to return a lock file whose pid is no longer the holder, after which the pid is killed. It is reached when the liveness probe reports running for 30 seconds without the service answering. The recorder did not open app/service.cpp in this segment.
- Likely impact: Killing a recycled pid.
- Why outside scope: Pre-existing, independent of any current change, and in a file no current segment owns. Reproducing it would require constructing a stale lock file and running the service, which is outside a recording segment.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): no existing record covers service_stop or a kill fallback. Searches for service_stop, for a kill, and for app/service.cpp returned no hits. The nearest matches concern process liveness in other files. 2026-12-27-pid-alive-fails-open-non-linux.md is about pid_alive_with_starttime in tools/server/server-kv-budget.cpp and server-kv-permit.cpp failing open on non-Linux, a different symbol in a different component. 2026-12-27-server-service-lock-never-closed.md is about a lock instance in server-service.cpp that is never closed, a resource-lifetime question rather than a stale-pid kill. A new file was created rather than an append.
