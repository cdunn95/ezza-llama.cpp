# repeated model-limit backoff rejections observed in production, cause not investigated

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: read-only check of the live log service after a deployment, 2026-12-28. The exact task identifier for that session was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: not identified. No source path or symbol was supplied. The log prefixes seen were "ensure_model" and "operator()", which are truncated in the log output and were not mapped to source by the recorder.
- Confidence: CONFIRMED observed. Cause NOT investigated, and deliberately so - no diagnosis was authorized.
- Observed evidence: Transcribed verbatim and deduplicated from the log, as supplied. The recorder did not re-derive it.
  "ensure_model: queued load of name=engineer did not go through: model limit reached, try again later"
  "operator(): claim refused model=engineer rid=-1 reason=backoff"
  Observed roughly 20 cycles between 08:20:18 and 08:20:54 on 2026-12-28, about once every two seconds.
- Likely impact: UNKNOWN. Either normal backpressure under a model limit, or a load request that will never succeed. The recorder has no basis to choose between the two and did not speculate.
- Why outside scope: it is deployment runtime behaviour on the main machine, not part of the cache change set, and no diagnosis was authorized.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): no existing record covers this symptom. The only record in the directory matching "backoff" is 2026-12-27-file-lock-acquire-no-attempt-cap.md, which is about the retry shape in common/file-lock.cpp and is unrelated. No record mentions a model limit, a queued load, or a claim refusal.
