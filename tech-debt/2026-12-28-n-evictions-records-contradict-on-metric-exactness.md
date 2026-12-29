# Two open records contradict each other on whether the n_evictions metric is exact

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An active implementation segment in this repository, reported 2026-12-28 by an engineer working that segment. The exact task identifier for that segment was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: tech-debt/2026-12-27-n-evictions-residual-inaccuracies.md and tech-debt/2026-12-28-already-gone-metric-not-portably-exact.md. The underlying subject is the n_evictions counter in tools/server/server-cache-disk.cpp remove() and its documentation in tools/server/server-common.h. No product code is implicated by this record; the subject is the two records themselves.
- Confidence: CONFIRMED, both records read directly.
- Observed evidence: Transcribed as supplied. The first record treats counting an already-absent file as a successful removal as "slightly wrong for the counter". The second states that on the current POSIX implementation the eviction metric is exact. Neither record references the other. Both remain open and unreconciled. A third record, tech-debt/2026-12-28-metric-help-text-missing-discontinuity-warning.md, restates the same discontinuity fact a third time, so the subject is spread across three files under three names.
- Likely impact: Future work reasoning about this counter inherits whichever record it reads first. The three-file spread means a reader searching for the discontinuity fact may find none of them.
- Why outside scope: An explicit instruction was given not to adjudicate these records during the current segment. Reconciling them requires a decision about which statement governs, which is not a recording decision.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): this finding is about the CONTRADICTION, and no existing record describes a contradiction between records. The three records it names were each checked: none references either of the others, and none carries a correction, supersession or reconciliation marker. No record in this directory covers conflicting debt records as a subject. A new file was created rather than an append, because appending to any one of the three would assert which of them governs, and that adjudication was explicitly not authorised.
