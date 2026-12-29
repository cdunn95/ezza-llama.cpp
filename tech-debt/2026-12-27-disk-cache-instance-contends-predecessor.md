# A new disk cache instance can contend with its own predecessor

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.h, near the comment "the disk cache, which is rebuilt on every load"
- Confidence: suspected (inferred, not reproduced)
- Observed evidence: INFERRED, not reproduced. A new `server_prompt_cache_disk` constructs its own `common_file_lock` over the same `.lock` path while a predecessor may still be draining. Different objects mean different open file descriptions, and flock does exclude between independent OFDs within one process, so this is NOT the double-hold defect.
- Likely impact: Potential startup stall on model reload.
- Why outside scope: It is not one of the two designs it surfaced from, and it was not reproduced.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## ADDENDUM 2026-12-28

Appended by a recordkeeping session on 2026-12-28. No product file, test, build, test run or git operation was performed for this addendum. The recorder did not open any source file in this segment; everything below is transcribed as supplied. Nothing above was deleted, reworded or re-statused.

- MECHANISM: CONFIRMED at the mechanism level. The constructor takes `dir_lock_scope` with an empty `keep_waiting`, and `common_file_lock::acquire` with an empty predicate never cancels, so it polls with exponential backoff indefinitely.
- IMPACT: NOT CONFIRMED. This must not be marked confirmed on a later reading. The mechanism being confirmed does not carry the impact with it.
- The earlier refutation in this record STANDS: flock binds to the open file description and `dir_lock_scope` releases in its destructor, so it cannot explain a permanent second-instance failure.
- New evidence that resolves the disagreement: the observable same-process interference between two cache objects was NOT flock. flock serialises them correctly. What it never serialised was the TMP WRITE REGION, because the directory lock is taken only AFTER the tmp is written.
- That tmp-write-region gap is a SEPARATE defect and is now fixed by exclusive-create tmp naming.
- Practical significance of this record is therefore LARGELY DISSOLVED. The contention this record predicted was not the cause of the observed interference, and the actual cause has been fixed elsewhere.
- Status: KEPT AS-IS. This record was NOT closed. It remains DEFERRED - requires explicit user dispatch. The addendum narrows its significance; closing it is a separate decision that was not authorised here.
