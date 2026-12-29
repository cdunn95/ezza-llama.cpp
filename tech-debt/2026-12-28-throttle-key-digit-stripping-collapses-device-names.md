# Normalizing digits out of log-throttle keys bounds the key space but collapses distinct device names into one bucket

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- READ THIS FIRST: the CURRENT behaviour is CORRECT and BOUNDED. This record does not describe a defect requiring repair. It exists so that the narrow loss below is not REDISCOVERED and "fixed" in a way that BREAKS THE BOUND. A future reader who finds this record and proposes an alternative should read the two rejected alternatives section before doing anything else.
- Originating task: Work on the static throttle maps in the admission path, 2026-12-28. A precise task identifier was not supplied to the recorder and is marked UNKNOWN. Not being fixed in scope.
- Affected path / symbol: tools/server/server-models-sched.cpp (`server_throttle_key()`, and the `deny` lambda key in `try_claim()`) and tools/server/server-models.cpp (the `warn_key` construction in `ensure_model_ready()`).
  LINE NUMBERS WERE NOT SUPPLIED for this finding, so none are recorded. The mechanism, not a line range, is the durable part.
- Confidence: the COLLAPSE is CONFIRMED BY SIMULATION over 160 clause instances. The MITIGATION is CONFIRMED BY READING the DEBUG path.
- Observed evidence: Transcribed as supplied. The recorder opened no source file and ran no simulation.

## Background: the predecessor defect, which is FIXED

Two static throttle maps (`deny_ts`, `warn_ts`) were becoming UNBOUNDED, because a refusal clause now embeds a live memory figure. Every cycle therefore produced a NEW key, and the throttle NEVER FIRED.

The fix strips all digit characters from the key text before using it as a map key. THAT IS CONFIRMED WORKING:

  - the key space is BOUNDED;
  - per-constraint separation is preserved (four constraints, four buckets);
  - the throttle FIRES again - verified by walking a deficit of 1234, 1235, 1236 MiB across cycles, which produce a BYTE-IDENTICAL key and exactly ONE map entry, because the timestamp assignment sits INSIDE the log branch and is only executed when the window has elapsed.

That last detail is the reason the bound holds: the map entry is created once per window, not once per key, so key churn cannot grow the map even in principle.

This predecessor defect is a DIFFERENT SUBJECT from this record and is not what is recorded here. It is fixed.

## The loss

`CUDA0` and `CUDA1` both normalize to `CUDA`, so they SHARE A BUCKET. A deficit on CUDA1 occurring within the 2-second throttle window of one on CUDA0 is SUPPRESSED, and the operator does not learn CUDA1 is short.

CONFIRMED by simulation over 160 clause instances spanning five device names and six quantities each:

  - deletion:    160 instances -> 8 distinct keys
  - replacement: 160 instances -> 8 distinct keys
  - pairs deletion merges but replacement separates:    0
  - pairs replacement merges but deletion separates:    0

The four figures are recorded together deliberately. The two zero rows are the ones that decide the alternatives discussion below: no pairing exists in which the replacement approach separates something deletion merges, or vice versa.

## The two alternatives already considered and rejected

Recorded because a future reader WILL propose these. Both were tried and both were rejected, for the reasons given.

  (a) Replace each maximal digit run with a fixed token instead of deleting. REJECTED: IT DOES NOT WORK. The `0` in `CUDA0` IS a maximal digit run, so this yields `CUDA<N>`, not `CUDA0`. The two transformations induce the IDENTICAL EQUIVALENCE RELATION on the input set. It would only make the key string more readable in a debugger.

  (b) Replace a digit run only when it is NOT preceded by a letter, so device-name digits survive. REJECTED: this DOES deliver device separation, but it converts BOUNDEDNESS from a property of the CODE into a property of the MESSAGE WORDING. Deletion is unconditionally bounded - no digit survives, ever. The adjacency rule is bounded only while every figure in every message reaching these keys is preceded by a space, `=` or start-of-string. A future clause writing `shortfall1234MiB` would SILENTLY RESTORE UNBOUNDED GROWTH with no test catching it. Trading an unconditional invariant for a conditional one to recover a narrow piece of information is a bad trade.

The distinction between (a) and (b) is the useful part for a future proposer. (a) fails on MECHANICS - it does not even achieve the separation it is for. (b) achieves the separation and fails on INVARIANT STRENGTH. They are not the same objection, and (b) in particular is not "we did not think of it".

## Why the loss is smaller than it first appears

This is the mitigation, and it is the main reason this record carries DEFERRED rather than anything more urgent.

Per-device detail is ALREADY AVAILABLE, UN-THROTTLED, at DEBUG. `log_admission_failed` is called at every refusal branch with NO rate limiting, and its `memory[...]` field lists every device with `:available=`, `:estimate=`, `:margin=` and `:deficit=`. An operator who needs to know which card is short has it there, EVERY TICK.

The throttled WARN is a SUMMARY, not the only source. The information lost to the collapsed bucket is not information lost from the system.

Additionally:
  - the staleness is bounded at ONE 2-SECOND WINDOW;
  - the suppressed line describes a TRANSIENT refusal that RESOLVES ON RETRY.

## Priority bounding, stated in both directions

Against urgency: the mitigation above, the one-window bound, and the transient nature of the suppressed condition. Nothing here is losing data or corrupting state.

Against dismissal: the bound is the valuable property, and it is UNCONDITIONAL. Any future change to the key normalization that makes boundedness contingent on message wording removes that property. The reason this record exists is to keep that trade visible to whoever next touches `server_throttle_key()`.

- Why outside scope: the fix is a DESIGN DECISION about whether to trade an unconditional bound for a conditional one, and THAT IS RESERVED TO THE OWNER. The current state is correct and bounded; this records a known narrow loss, not a defect requiring repair.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Not to be done from this record

- Do not "fix" the CUDA0/CUDA1 collapse by replacing digit runs with a token. Alternative (a) does not work; it yields `CUDA<N>` and merges the same pairs.
- Do not adopt the letter-adjacency rule without the owner's decision. Alternative (b) works mechanically but makes boundedness depend on message wording, and a single clause shaped like `shortfall1234MiB` would silently restore unbounded growth with no test catching it.
- Do not read this record as reporting a broken throttle. The throttle is fixed and firing again.
- Do not treat the missing per-device WARN detail as missing observability. It is available un-throttled at DEBUG via `log_admission_failed`.

Recorder's dedup note (2026-12-28, recording segment): checked this directory before creating this file. Searches covered `throttle`, `deny_ts`, `warn_ts`, "throttle key", "key space", `unbounded`, "device name", `CUDA0`, `server_throttle_key`, `ensure_model_ready` and `log_admission_failed`.

ALL of these returned ZERO hits except `unbounded`, whose eight hits are all unrelated subjects (recycled PIDs, file-lock attempt caps, the cache entry-count bound, the permit pool's log silence, the dependant-sweep convention note, stranded permit slots, index refresh lookup, and tmp max-age). NOT ONE concerns a log throttle.

NOTABLE CONSEQUENCE, reported rather than acted on: the PREDECESSOR defect - the unbounded `deny_ts` / `warn_ts` maps caused by a refusal clause embedding a live memory figure - ALSO HAS NO RECORD in this directory. There was no record about the unbounded throttle maps themselves to append to, and creating one was not authorised in this segment, since the dispatcher identified it as fixed and a different subject. So the fix that introduced this narrow loss is itself undocumented here. That gap is reported to the dispatcher and was NOT filled.

No existing record covers this subject, so a new file was created rather than an append. There were no near-neighbours to reject: the search terms for the throttle machinery return nothing at all in this directory.

No fix beyond the two rejected alternatives recorded above is proposed, implied or admissible from this record.