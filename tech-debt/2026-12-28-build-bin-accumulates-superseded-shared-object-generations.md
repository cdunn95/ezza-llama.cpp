# build/bin accumulates superseded shared-object generations

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An active implementation segment in this repository, reported 2026-12-28 by an engineer working that segment. The exact task identifier for that segment was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: build/bin/ - the shared objects libggml-base.so.*, libllama.so.*, libllama-common.so.* and libmtmd.so.*. No source file or source symbol is implicated.
- Confidence: CONFIRMED, by directory listing. Transcribed as supplied; the recorder did not re-list the directory in this segment.
- Observed evidence: Transcribed as supplied. Three generations each of libggml-base.so.*, libllama.so.*, libllama-common.so.* and libmtmd.so.* coexist, dated 20 Dec, 21 Dec and 28 Dec. The build tree has been incrementally rebuilt rather than recreated.
- Likely impact: Disk usage, a mild risk of linking against an unintended generation, and it makes build-tree staleness hard to judge from artifacts alone. This matters operationally because a stale shared library fails SILENTLY in this project.
- Why outside scope: Not part of any current implementation segment.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): no existing record in this directory covers accumulated build-tree generations. The nearest matches have different symptoms. 2026-12-28-shared-library-size-identical-across-differing-builds.md is about one .so whose byte size did not move across three builds, a staleness-signal question, not about superseded generations coexisting. 2026-12-28-test-group-count-does-not-reconcile.md records a false-green risk from one stale build/bin/test-server-component binary, a test binary rather than the shared-object set, and a different symptom. Neither record mentions multiple dated generations of the same library. A new file was created rather than an append.
