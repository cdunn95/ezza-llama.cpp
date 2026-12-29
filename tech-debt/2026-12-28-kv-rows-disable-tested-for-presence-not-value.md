# LLAMA_KV_ROWS_DISABLE is tested for presence, not value, so setting it to 0 does not re-enable the feature

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: A read-only verification of the deployment configuration, 2026-12-28. A precise task identifier was not supplied to the recorder and is marked UNKNOWN. The finding is incidental to everything else in flight and is being recorded, not fixed.
- Affected path / symbol: src/llama-context.cpp, around lines 441-452. The environment variable `LLAMA_KV_ROWS_DISABLE`, read into a `const char *` and branched on with `if (!LLAMA_KV_ROWS_DISABLE)`. Related parameter: `cparams.auto_fkvr`.
  LINE NUMBERS ARE POINT-IN-TIME AND UNRELIABLE. They were read from a working tree that other engineers were actively editing. Do not treat them as current. The mechanism, not the line numbers, is the durable part.
- Confidence: CONFIRMED by reading, as supplied. The recorder did not open the source file in this segment, ran nothing, and reproduced nothing.
- Observed evidence: Transcribed as supplied.
  The code reads the variable into a `const char *` and then branches on `if (!LLAMA_KV_ROWS_DISABLE)`. That is a bare NULL check. Any non-null value - including the literal string `"0"` - takes the else branch, which logs `LLAMA_KV_ROWS_DISABLE set, disabling kv_rows` and sets `cparams.auto_fkvr = false`.
- Likely impact: An operator who believes `LLAMA_KV_ROWS_DISABLE=0` re-enables fused kv_rows will find it still disabled, with a log line asserting that it was disabled. The failure is silent in the sense that matters here: the log line is technically truthful, so it does not look like a bug. The operator set the variable to a falsy-looking value and the system told them, correctly, that the variable was set. Nothing contradicts them.
- Why outside scope: It is not one of the named requirements, it causes no current failure, and fixing it means changing argument-parsing semantics in src/llama-context.cpp, which is outside every workstream currently authorized.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Current deployment status: NO active defect

The owner's `.env` sets `LLAMA_KV_ROWS_DISABLE=1`, which is the intended value for disabling the feature. The deployment therefore behaves as intended today.

This is recorded as a LATENT TRAP for anyone who later tries to re-enable the feature by setting the variable to `0` rather than UNSETTING it. Unsetting is the action that works. Setting it to `0` does not.

Do not read this record as a live operational problem. There is none.

## What the correct action is, recorded so the trap is not re-found the hard way

To re-enable fused kv_rows: UNSET the variable, or remove it from the environment. Do not set it to `0`, `false`, `no` or any other value that reads as off. Any value that is present and non-null disables the feature.

This is a statement of what the code does, recorded as evidence. It is not a proposed fix and it does not authorize changing the parsing semantics.

## Recorder's dedup note (2026-12-28, recording segment)

Checked this directory by component and by symptom before creating this file. Searches covered `LLAMA_KV_ROWS_DISABLE`, `KV_ROWS`, `kv_rows`, `auto_fkvr`, `fused_kv_rows`, `fkvr`, plus a general sweep for presence-versus-value and environment-variable parsing records: `presence`, `set but`, `empty string`, `getenv`, `bare NULL`, `NULL check`, `argument parsing`, `env var`, `.env`.

ZERO hits for the variable and for every one of its related symbols. A new file was created rather than an append.

Nearest neighbours, checked and rejected as duplicates:
  - 2026-12-28-is-committed-asserts-presence-not-content.md - the closest in ABSTRACT SHAPE, a check that tests for presence where content or value is what matters. But it concerns a production predicate `is_committed()` that could return true for stale content, a live latent defect in validation. It is not about environment-variable parsing and names neither this variable nor this file.
  - 2026-12-28-llama-cache-defaults-to-relative-path.md - the only record matching an argument or environment sweep, and it concerns a cache path default, not a boolean-disable flag's parse semantics.
  - 2026-12-28-deployment-deviation-warnings-on-two-replicas.md and 2026-12-28-metric-help-text-missing-discontinuity-warning.md - deployment and diagnostics records that touch configuration but neither concerns this variable.

No existing record covers this subject. Nothing was merged and no other record was edited for it.

No fix, remedy or semantics change is proposed, implied or admissible from this record.