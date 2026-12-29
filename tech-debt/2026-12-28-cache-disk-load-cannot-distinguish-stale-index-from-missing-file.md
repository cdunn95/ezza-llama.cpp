# load() cannot distinguish a stale index from a missing file, so its return value is not a diagnosis

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An active implementation segment in this repository, reported 2026-12-28 by an engineer working that segment. The exact task identifier for that segment was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol load().
- Confidence: CONFIRMED by reading, as supplied. The recorder did not open the file in this segment.
- Observed evidence: Transcribed as supplied. load() returns false in both cases, so the return value carries no information about which occurred.
- Likely impact: Not a bug so much as a trap. It means load()'s return value is not a usable signal for this whole class of defect, which is why index-membership checks had to carry the tests that depend on it.
- Why outside scope: There is no defect to fix. This is recorded so a future reader does not mistake the return value for a diagnosis. Changing the signature or the return contract would be a product change, which is outside a recording segment.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): no existing record covers what load()'s return value does and does not mean. Searches for the return-value ambiguity returned no hits. The nearest matches concern different subjects in the same file. 2026-12-28-is-committed-depends-on-post-rename-stat.md is about is_committed() returning false for a committed file, a different symbol and a different predicate. 2026-12-28-stale-skip-residual-cases.md is about refresh() skipping a stale entry, not about load()'s signalling. A new file was created rather than an append.
