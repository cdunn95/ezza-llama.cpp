# No mechanism links a corrected or superseded premise to the records that cited it

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- KIND: PROCESS / CONVENTION NOTE. This is NOT a product defect and NOT a code defect. It is a gap in how THIS DIRECTORY records itself. It is deliberately distinct in kind from the other records in this directory, which describe defects in the product, its tests or its deployment. A reader scanning these records for product work should skip this one. It carries the DEFERRED status convention only because that is the convention this directory has for holding an open item; the status does not imply there is product work pending.
- Originating task: UNKNOWN as a product task - this is an observation about the RECORDING PROCESS itself. Surfaced across three recording sessions into tech-debt/ on 2026-12-28, and authorised for recording by the owner on 2026-12-28 after being deferred three times. No product requirement is involved.
- Affected path / symbol: the tech-debt/ directory's correction convention. There is no single file or symbol at fault; the gap is a property of how a correction or refutation is recorded and of what happens to records that quoted the corrected thing. Every record that has ever repeated a premise is potentially affected.
- Confidence: SPLIT, and the two halves are not equally strong.
  - The THREE INSTANCES below are CONFIRMED. Each was observed directly in this directory, by the sessions that hit it.
  - The claim that NO dependant-sweep procedure exists is CONFIRMED BY SEARCH, with a stated limit: those searches were run by record-recording sessions looking for a subject to write up. They were NOT a systematic audit of the recording convention. The negative result is strong but not exhaustive, and a reader should not treat "searched for and not found" as "proven absent".
- Observed evidence: Transcribed as supplied by the owner, plus the recorder's own direct observations from the current segment.
- Likely impact: UNBOUNDED, and that is the reason this is recorded rather than filed as a minor note. Each refutation risks leaving stale claims sitting in whichever records quoted it. A reader who lands on a dependant record FIRST - without ever reaching the refutation - takes away a false mechanism and may discard correct analysis along with it. The third instance below shows the failure is not confined to product defects: it reaches HISTORICAL EVIDENCE too, where a quoted literal stops resolving and the record can look unreliable when it never was.
- Why outside scope: This is a process observation about the recording convention, not a defect in any named deliverable. Acting on it would mean auditing all 89 records that existed when it was recorded, which is not authorised and would consume the session. Record it; do not audit.
  General: This is an incidental finding surfaced during the recording task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## The three confirmed instances

This is the THIRD instance of one pattern in this directory: a fact changed, and the records carrying that fact were not updated. All three are in this directory and all three are confirmed.

1. THE MULTIMODAL MEDIA-RETENTION PREMISE WAS REFUTED. The premise that multimodal cache entries retain fully decoded media was false. `mtmd_input_chunk_save()` saves metadata only and the loaded chunk is always a placeholder; `mtmd_image_f32::serialize()` omits `buf` and `deserialize()` clears it. Retained decoded bytes per disk entry are ZERO. The refuting record is `2026-12-28-multimodal-entries-retain-decoded-media-chunks.md`, whose status is CLOSED - premise refuted, no change required.

2. A RECORD CARRYING THE REFUTED PREMISE PROPAGATED IT INTO ITS OWN CORRECTION. `2026-12-27-index-retains-full-token-vector.md` carried the refuted mechanism across into its own `Correction (a)`, telling readers they would "UNDERESTIMATE the multimodal case by a large factor". That propagation happened WITHIN A SINGLE SEGMENT: the addendum pointing at the multimodal record was written by the same session that created that record, and the unverified mechanism was carried across without independent checking. Now corrected, by a dated correction appended to that record on 2026-12-28. This is the instructive one, because it shows the gap is not only cross-session: a session can hold two premises at once and propagate the unverified one into a section written to correct something else.

3. A QUOTED LOG LITERAL STOPPED RESOLVING, WITH NOTHING LINKING THE TWO RECORDS. `2026-12-28-repeated-backoff-rejections-in-production.md` quotes the production log line `model limit reached, try again later` verbatim as its evidence. That literal has since been removed from the tree and replaced by four per-constraint clauses, as part of an in-flight change to the admission-failure path. A dated addendum recording this was appended to that record on 2026-12-28; nothing else linked the two.

## What the gap actually is

In all three cases THE REFUTING OR SUPERSIDING SESSION HAD TO HUNT FOR DEPENDANTS BY HAND.

- Nothing in this directory records which record cites which. There is no citation graph, no manifest, and no index - see the ordinals record noted below, which establishes directly that no manifest, no index file and no README exist in this directory.
- No record describes a dependant-sweep procedure. The searches that establish this are listed in the dedup note.
- So a refutation reaches a dependant record only if some later session happens to notice, and the only reliable notice mechanism so far has been a human dispatcher remembering to ask.

The consequence is that the directory's correctness depends on individual sessions having the situational awareness to sweep, and it has not had that consistently. The two bounded mentions of this observation that already exist - one in `2026-12-27-index-retains-full-token-vector.md`, which notes that "the refuting session had to hunt for dependants BY HAND" and calls it an observation about the recording convention, and one in the same directory's ordinals record - are both scoped to their own incident and neither states the convention gap as its subject.

## Why the third instance matters more than it looks

Instances 1 and 2 are about product mechanisms being wrong. Instance 3 is different in kind: the record was ACCURATE WHEN WRITTEN and its analysis is not wrong in any respect. Its EVIDENCE just stopped resolving against the current tree. That is the case most likely to be misread, because a reader who greps for the quoted string, finds nothing, and concludes the record is unreliable will throw away a correct observation about past production behaviour. The failure mode here is not a false claim. It is the destruction of a true one by a later change it could not have anticipated.

## What is deliberately NOT done here

- NO DEPENDANT-SWEEP PROCEDURE IS PROPOSED. A proposal for a new procedure is a decision for the owner, not something to invent in a record. This record reports the problem only.
- No audit of the directory was performed. All 89 records that existed at the time of writing were NOT checked for stale premises. Only the three named instances above are recorded, because only those three are confirmed. Any other dependant records, if they exist, are UNKNOWN and uncounted.
- No existing record was edited to add a cross-reference, beyond the two addenda named in instances 2 and 3.
- The two in-incident mentions of this observation were left in place and were not consolidated into this record, because consolidating them would mean editing records outside the authorised scope.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on this subject before creating this file. Searches covered `dependant`, "dependent record", `propagat`, "stale claim", "correction did not reach", "every carrier", "other record repeats", "refuted premise", "premise refut", "process note", `convention`, "recording convention", `supersede` and `supersession`. Additional searches for procedure-shaped phrasing - "dependant sweep", "sweep for dependants", "search for records that", "records that cited", "records citing", "find every record", "all records that", "by hand", "hunt", "no procedure", `checklist` - returned only the in-incident mentions described above.

NO existing record has this convention gap as its subject, so a new file was created rather than an append. The candidates that surfaced, all read and all rejected:

  - 2026-12-28-debt-record-ordinals-have-no-durable-anchor.md - THE CLOSEST IN KIND, and the format precedent this record follows. It is also a PROCESS / CONVENTION note about this directory rather than a product defect. But its subject is RECORD IDENTITY: ordinals are assigned by alphabetical filename position, so every new file silently renumbers the ones after it. That is about how a record is ADDRESSED. This record is about what happens to a record's CONTENT when the fact it quotes changes. Different gap, same directory, same class of note. Neither covers the other.
  - 2026-12-28-multimodal-entries-retain-decoded-media-chunks.md - instance 1 above. It records its OWN refutation in detail, including a dedup note about searching for records repeating the premise, but it does not state the general convention gap and does not claim to cover it.
  - 2026-12-27-index-retains-full-token-vector.md - instance 2 above. Its correction carries a bounded, in-incident version of this observation and explicitly scopes it to that record's own incident, stating that it proposes nothing about the convention.
  - 2026-12-28-d6-dram-under-charge-premise-refuted.md - a premise refutation, and the FIRST of the two refutations referenced by instance 2. It records its own refutation, not the linkage gap.
  - The `supersede` / `supersession` hits (build/bin superseded shared-object generations, refresh() fingerprints, commit-message undercounts, expected-red marker mechanism, n_evictions metric) are all about product or build artefacts being superseded, not about RECORDS superseding records. Unrelated.

No fix, remedy, procedure or audit is proposed, implied or admissible from this record.

## ADDENDUM 2026-12-28 - a FOURTH instance, with a different trigger

Appended by a recordkeeping session on 2026-12-28. Append-only: nothing above was deleted, rewritten or paraphrased, including the "three confirmed instances" heading and the count it carries.

THE FOURTH INSTANCE. In `2026-12-28-file-lock-logs-create-directories-failure-on-every-attempt.md`, a passage recorded the `mtx` question as "UNDER INVESTIGATION, NOT AS A FINDING" and stated that it "must not be cited as settled in either direction". That text went stale when the investigation concluded, and was corrected the same day.

WHY THIS INSTANCE IS DIFFERENT FROM THE PREVIOUS THREE, and worth recording as such:

- The earlier instances were a CORRECTED PREMISE propagating into records that cited it.
- This one was a PENDING FACT belonging to another agent's in-flight work. It was recorded as pending deliberately, so that it would not be prejudged before that agent finished. It then went stale THE MOMENT THAT AGENT CONCLUDED.

THE FAILURE MODE IS THE SAME - durable text asserting a transient state, with no mechanism to revisit it. THE TRIGGER IS DIFFERENT: not a correction arriving, but A COLLEAGUE FINISHING.

That distinction matters for how the gap is closed. A sweep triggered by premise corrections would never have caught this instance, because nothing was corrected when it went stale. The record became wrong by the world moving, not by a fact being revised.

THE GENERALISABLE LESSON: any record that captures another agent's in-flight question needs A NAMED OWNER AND A REVIEW TRIGGER, or it becomes a stale assertion the next reader inherits.

- Likely impact of this instance specifically: bounded, and smaller than the pattern's usual impact, because it was corrected within the same day and by the same session. It is recorded because the trigger is a new one, not because this case was costly.
- Why appended rather than filed separately: the subject is this record's own pattern, and the instruction was to fold the instance in rather than create a parallel record.

What was deliberately NOT done here: the three-instance framing above was left intact rather than renumbered, the pattern was not restated, and no directory-wide audit was performed to look for further pending-fact instances.
