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

## ADDENDUM 2026-12-28 - the quoted log literal no longer exists in the tree. The record was ACCURATE WHEN WRITTEN and its analysis is not wrong.

Appended by a recordkeeping session on 2026-12-28. Nothing above this section was deleted, reworded, struck through, reordered or "corrected". No product file, test, build, cmake, make, ninja, ctest or git write was performed for this addendum, and nothing outside tech-debt/ was touched.

### The evidence literal has been removed from the tree

The production log line quoted verbatim at line 9 above, `model limit reached, try again later`, HAS SINCE BEEN REMOVED from the tree. It was replaced by four distinct per-constraint clauses, as part of an in-flight change to the admission-failure path.

THE CHANGE IS IN FLIGHT, NOT LANDED. It has not been committed or pushed, and its final state is NOT settled. This addendum points at it and describes it as in flight; it does not describe what the four clauses say, whether they are correct, or what the admission path looks like once the change finishes. The recorder did not open the changed file and did not investigate the change.

Recorder's own read-only observation, made while writing this addendum, which pins the change as uncommitted: the literal is STILL PRESENT in HEAD, at `tools/server/server-models.cpp`, and ABSENT from the working tree. So the removal exists only as an uncommitted working-tree modification. That is the concrete sense in which "in flight" is true here, rather than a figure of speech.

### What a reader who greps for the old string will find, and what they must not conclude

A reader who greps the code for `model limit reached, try again later` WILL FIND NOTHING in the product or test sources. The only remaining hit in the tree is this record, which quotes it as evidence.

THAT IS EXPECTED. DO NOT CONCLUDE THAT THIS RECORD IS UNRELIABLE.

The record describes PAST PRODUCTION BEHAVIOUR. It was accurate when it was written, and it is a transcription of what a live log service actually emitted on 2026-12-28 between 08:20:18 and 08:20:54. Nothing about its analysis is wrong. The literal stopped resolving against the CURRENT TREE because the tree moved after the observation was made. A historical quotation going stale is not the same thing as a claim being false, and this record makes no claim about current code.

The quoted lines above are therefore PERMANENTLY PRESERVED as historical evidence, byte for byte. Removing or "correcting" the literal would destroy the evidence this record exists to carry, and would leave a future reader unable to tell what production actually printed. It was left exactly as written.

### This is the THIRD instance of one pattern in this directory

A fact changed, and the records carrying that fact were not updated:

1. The multimodal media-retention premise was refuted - `2026-12-28-multimodal-entries-retain-decoded-media-chunks.md`.
2. `2026-12-27-index-retains-full-token-vector.md` carried that refuted mechanism across into its own `Correction (a)`, telling readers they would "UNDERESTIMATE the multimodal case by a large factor". Now corrected.
3. This record, whose quoted log literal a later change removed, with nothing linking the two.

In every case the refuting or superseding session had to hunt for dependants BY HAND, and no record described a dependant-sweep procedure. That reusable observation is now recorded as its own record: `2026-12-28-no-dependant-sweep-mechanism-for-corrected-premises.md`. That record is a PROCESS / CONVENTION note, not a product defect, and it proposes no procedure. It is named here so that a reader landing on this record from the grep dead end can find the general explanation for why this happens.

WHAT IS AND IS NOT CLAIMED ABOUT THAT THIRD RECORD. It records the same three instances, including this one. It does not audit the directory, and the absence of any other dependant record is UNKNOWN rather than established. Do not read the cross-reference as a sweep having been performed.

### What this addendum does NOT change

- The subject of this record is unchanged: repeated model-limit backoff rejections observed in production, cause not investigated. It is NOT reopened, and the cause remains uninvestigated, exactly as originally recorded.
- The Status line is unchanged: DEFERRED - requires explicit user dispatch.
- The Confidence line is unchanged. CONFIRMED observed still describes what was observed. Nothing here upgrades or downgrades it.
- The Likely impact line is unchanged, and this addendum does not resolve it. Whether the production cycles were normal backpressure under a model limit, or a load request that would never succeed, is STILL UNKNOWN. The removal of the literal says nothing about which it was, and the record's refusal to choose between the two stands.
- No fix, remedy or diagnosis is proposed.

Recorder's dedup note (2026-12-28, addendum segment): this is an ADDENDUM to the existing record above, not a new record, and no second file was created for this subject. Before appending, the recorder searched the directory for other records carrying the same literal: `model limit reached, try again later` returns exactly one hit in tech-debt/, this file. No other record quotes it, so no other dependant record was left standing. No other record was audited, edited or investigated.