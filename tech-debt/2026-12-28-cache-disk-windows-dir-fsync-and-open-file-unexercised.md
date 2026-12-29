# Windows paths in the durability work are unexercised

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An active implementation segment in this repository, reported 2026-12-28 by an engineer working that segment. The exact task identifier for that segment was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol dir_fsync() and the open_file() helper.
- Confidence: CONFIRMED by reading, as supplied. The recorder did not open the file in this segment.
- Observed evidence: Transcribed as supplied. dir_fsync() is a no-op returning true on Windows, and open_file() uses _wfopen there. The validation environment is Linux only, so neither path has been executed.
- Likely impact: Platform-specific behaviour is unverified. Notably, a no-op that returns true means a Windows build would report directory durability it does not provide.
- Why outside scope: No Windows validation environment is available. Executing either path would require a platform this workstream does not have.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): no existing record covers the Windows behaviour of these symbols. A search for "Windows" across the directory returned no hits. The nearest matches concern non-Linux or non-portable behaviour elsewhere. 2026-12-27-pid-alive-fails-open-non-linux.md is about pid_alive_with_starttime in tools/server/server-kv-budget.cpp and server-kv-permit.cpp, different symbols. 2026-12-28-already-gone-metric-not-portably-exact.md is about the portability of an eviction metric claim, not about dir_fsync() or open_file(). 2026-12-27-no-directory-fsync-after-rename.md is the record that the directory-fsync work answered; it is the origin of the code, not a statement about its Windows behaviour. A new file was created rather than an append.
