# Tmp files that do not match the strict grammar are never removed

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - the recorder was not supplied with a task identifier or scope statement for this finding. It was reported by an engineer working an active implementation segment on 2026-12-28. Where the supplied text names a neighbouring scope, that context is carried below rather than invented here.
  The supplied scope context is that this is a deliberate, safe-direction narrowing and not one of the eight outcomes.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol `parse_tmp_name()`.
- Confidence: CONFIRMED, as supplied. The recorder did not open the file or run the history check in this segment.
- Observed evidence: Transcribed as supplied.
  The parser now requires exactly two numeric parts and a literal `.tmp` suffix. The previous parser tolerated zero, one or two parts and never checked the suffix, cutting four characters positionally. A tmp-shaped file the writer would never produce - for example `{valid}.cache.tmp` or `{valid}.cache.123.tmp` - is now never removed by anything.
  History check, as supplied: `git log -S'.tmp'` shows the format has been `{pid}.{serial}` since fork commit `801d5dbcc7`, so no build of this fork ever produced the looser shapes.
  Recorded with it, per instruction: an aged FOREIGN tmp whose writer pid is still alive is now kept indefinitely. That is correct behaviour under the "elapsed age is not proof of death" requirement, but a hung foreign writer can hold disk until it dies. Bounded by the number of replicas.
- Likely impact: Unattributable files accumulate. Being strict is the safe direction - an unattributable file is never unlinked. The exposure is bounded: the history check says no build of this fork produced the looser shapes, so the accumulation would have to come from something other than this writer.
- Why outside scope: A deliberate, safe-direction narrowing, and not one of the eight outcomes. Loosening the parser to reclaim such files would trade the safe direction for coverage, which is a design decision.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on parse_tmp_name or tmp-file reclamation. Searches covered parse_tmp_name, TMP_MAX_AGE, ".tmp", strict grammar and tmp name format. No existing record covers non-matching tmp files going unreclaimed. The nearest match is 2026-12-27-tmp-name-parse-duplicated.md, which records that the tmp-name parse logic is duplicated in `is_file_name_tmp()` and the janitor's own-tag detection. That record is a refactor hazard about the parse being written twice; it says nothing about the grammar being narrowed or about files failing to match it. Related but distinct, so a new file was created rather than an append. 2026-12-28-suspect-file-persists-when-no-write-is-queued.md concerns a suspect flag, not tmp naming.

## ADDENDUM 2026-12-28 - a test asserts this file IS removed, contradicting this record. UNRESOLVED.

Appended by a recordkeeping session on 2026-12-28. Append-only: nothing above this line was deleted, rewritten, reordered or paraphrased. This addendum does NOT resolve the record and does NOT change any claim in it.

WHERE THIS ADDENDUM AND THE TEXT ABOVE DISAGREE, NEITHER IS AUTHORITATIVE. That disagreement is the subject of this addendum.

### The contradiction, as supplied

A validation run reported that `server_prompt_cache_disk` is now green at 1-of-81, with a single red assertion, and that this red assertion IS THIS RECORD'S EXAMPLE:

  - Failing assertion name: `shared, tmp file removed`.
  - The test plants a file named `<real-entry-name>.tmp`, i.e. `{valid}.cache.tmp`.
  - That name has ZERO numeric dot-parts. The strict tmp-name grammar this record documents requires EXACTLY TWO. So `parse_tmp_name` returns false and NOTHING removes the file - which is exactly what this record states.

SO: THE TEST ASSERTS THE FILE IS REMOVED, AND THIS RECORD SAYS NOTHING REMOVES IT. ONE OF THE TWO IS WRONG.

WHICH ONE IS WRONG IS UNRESOLVED AND WAS NOT DETERMINED. It was not determined by the recorder, who read neither the test source nor any product file, and was instructed not to. No verdict, no leaning and no candidate resolution is recorded here. Do not infer one from this addendum.

### NEWLY VISIBLE, NOT NEWLY BROKEN - record this precisely

This assertion had ZERO occurrences in the prior baseline run, because a truncating guard made it UNREACHABLE. It has ONE occurrence now because that guard passes.

NOTHING REGRESSED. A previously unreachable assertion became reachable, and its PRE-EXISTING contradiction surfaced. This is not a new defect introduced by the change set, and this addendum must not be read as reporting one.

### The assertion was NOT weakened

THE ASSERTION WAS NOT WEAKENED, SKIPPED, DELETED OR MADE NON-DETERMINING. State this explicitly to any future reader: it was left red on purpose.

The owner's standing rule is that a documented gap beats a green test that proves nothing. This red assertion IS the gap being documented, which is why it was left failing rather than silenced.

### Confidence

CONFIRMED for the mechanism: the grammar mismatch, and the verbatim match between the failing case and this record's example, as supplied by the reporting build engineer. UNRESOLVED as to which of test or record is wrong.

The recorder did not verify either side. No product file was read, no test was run, and this record's own text was not re-derived.

### Likely impact

EITHER a real gap where orphan tmp files accumulate forever, OR a test asserting behaviour that was never intended. WHICH ONE IS UNKNOWN, because the question was not resolved. Both branches are live.

### Not to be done from this addendum

- Do not resolve which of the test or this record is wrong from this addendum. Its value is that the contradiction is recorded as unresolved.
- Do not weaken, skip, delete or restate the `shared, tmp file removed` assertion on the basis of this addendum.
- Do not treat this as a regression caused by the change set. See "NEWLY VISIBLE, NOT NEWLY BROKEN" above.
- Do not read the confirmed mechanism as a decision that this record is correct. The mechanism is confirmed; the verdict is not.

Recorder's dedup note (2026-12-28, recording segment): searched this directory for `tmp-files-failing-strict-grammar`, `parse_tmp_name`, `shared, tmp file removed`, `stale-serial-tmp`, `strict grammar`, `cache.tmp`, `zero numeric dot-parts` and `dot-parts`. This record owns the disputed claim, so the addendum was APPENDED HERE rather than filed as a new record - a separate file would be a duplicate of this one.

Neighbour checked and NOT merged: `2026-12-28-stale-serial-tmp-test-may-pass-on-timing.md` concerns a different stale-tmp test and a different question (timing-dependent pass, and the sweep gate). It does not assert anything about `{valid}.cache.tmp` removal. It was NOT edited.

Neither side of the contradiction was investigated, and no resolution is proposed, implied or admissible from this addendum.
