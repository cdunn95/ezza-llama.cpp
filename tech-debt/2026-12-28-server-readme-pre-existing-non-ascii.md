# tools/server/README.md contains pre-existing non-ASCII characters

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An active implementation segment in this repository, reported 2026-12-28 by an engineer working that segment. The exact task identifier for that segment was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: tools/server/README.md. A non-ASCII test fixture, and box-drawing characters in a directory-tree example. No line numbers were supplied; the affected lines were not identified by the reporter.
- Confidence: CONFIRMED, by direct inspection by the reporting engineer. The recorder did not re-inspect the file in this segment.
- Observed evidence: Transcribed as supplied. Neither the fixture nor the box-drawing characters is on any line changed during the current work; both predate it.
- Likely impact: Cosmetic. Recorded because the project's code style requires ASCII, so a future ASCII sweep would otherwise flag these as new violations.
- Why outside scope: Pre-existing, and unrelated to any current segment. Touching the file to normalise it would be an unrequested product-file edit.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): searched the directory for this file and for ASCII or non-ASCII as a subject. No record names tools/server/README.md, and no record mentions an ASCII or character-set requirement. A new file was created rather than an append.
