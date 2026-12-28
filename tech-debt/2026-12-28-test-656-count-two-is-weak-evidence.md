# The existing test at tests/test-server-component.cpp:655-656 does not bless F1, and its count of 2 is weaker evidence than it looks

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV / prompt-cache disk workstream. A reviewer, arguing that F1 (the claim that the refresh merge loop can preserve a stale entry) was real, cited this test as confirmation. The citation is wrong in one direction and weak in another. Both are recorded here so neither is repeated and so the weaker point is not lost.
- Affected path / symbol: tests/test-server-component.cpp, lines 655-656, the index-entry-count assertion after one of two files is removed.
  LINE NUMBERS ARE POINT-IN-TIME. tests/test-server-component.cpp was being edited by another engineer while this record was written, and that file was NOT opened by this segment. Everything below is transcribed from the agent that built and ran the test and is attributed to them.
- Confidence: CONFIRMED by the agent that built and ran the test, established two ways by that agent. Not established by this segment, which did not open the file and ran nothing.
- Likely impact: Two separate errors, and they pull in opposite directions, which is why both are recorded.
  1. Over-claim. The reviewer read the expected count of 2 as a test that "blesses F1". It does the opposite: 2 is the value that means the deletion took effect. A stale entry surviving the refresh would make it 3. Cited as support for F1, this test is actually evidence against the F1 failure mode.
  2. Under-claim, and this is the durable half. The same count of 2 is ALSO produced by a third case: no refresh ran at all, where the index simply stays {id1, id2}. So the assertion cannot distinguish "refresh ran and dropped the deleted name" from "refresh never ran". It rules out one failure mode and proves nothing about the other.
  The practical lesson generalises past this test: an expected count is only as discriminating as the number of distinct behaviours that produce it. Before reading a count assertion as proof that a code path executed, enumerate the other paths that yield the same number. A green count can be satisfied by the absence of the thing being tested.
- Why outside scope: it is a reading of an existing test, not a defect in one. Nothing here asks for a change to the test or to product code. It is recorded because the reviewer's citation is about to be repeated, and because the weaker-evidence point would otherwise be lost behind the refutation of F1.
  General: This is an incidental finding surfaced during the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Half 1 - the reviewer miscounted what the test sets up

The reviewer's claim, as supplied:

> tests/test-server-component.cpp:656 "explicitly expects two entries after one of two files was removed, blessing F1."

That is wrong. Supplied verbatim by the agent that built and ran the test:

> "Position A's characterisation miscounts: A did not have 'two files' of which one was removed. A had
>  two, one was deleted and one was added by B. `2` is the value that means the deletion took effect;
>  a surviving stale entry would make it `3`."

The setup is not "two files, one removed". It is two files to begin with, one deleted and one added. The expected count of 2 is therefore the count that means the deletion landed. If the refresh had kept the deleted name, the count would be 3. ANNOTATED 2026-12-28 (count disambiguation) - DO NOT MERGE THIS "2" WITH THE "2" IN 2026-12-28-refresh-indexes-fingerprints-it-never-reads.md line 111. Same numeral, different test, opposite valuation. HERE: this is the PRE-EXISTING test at tests/test-server-component.cpp:655-656, whose setup begins from two files with one deleted and one added, so the expected count of 2 is the CORRECT outcome and a surviving stale entry would make it 3. THERE: that record's Limits item (a) concerns the NEW purpose-built scenario-2 test written for the F1 refutation, where the correct expected count is 1 and 2 is what the DEFECTIVE behaviour would have produced; its author's guard assertion asserted the defect's number. The two "2"s are not the same quantity and neither record is in error. A reader who merges them sees a flat contradiction that does not exist.

So this test cannot be cited as blessing F1. It rules out the F1 failure mode.

## Half 2 - and even that is weaker than the count suggests

This is the more interesting half, and it cuts against the test rather than for it. Supplied verbatim:

> "the value `2` is also produced by a third case - no refresh ran at all, where a's index stays
>  {id1, id2} = 2. Both 'correct refresh' and 'no refresh' yield 2. Line 655 does not settle it,
>  because load() failing on a missing file does not by itself require an index refresh.
>
>  So line 656 rules out the F1 failure mode (refresh keeps a deleted name -> 3), but it does not by
>  itself prove that a refresh executed. It is weaker evidence than the count alone suggests."

At least two distinct behaviours produce the expected value 2: correct refresh, and no refresh at all. The supplying agent called the second one "a third case" in its enumeration. A count assertion is only evidence that a path ran if exactly one path produces the number. Here two do, so the assertion cannot carry that weight on its own.

Note also the load() point, which is the reason the ambiguity survives: load() returning false on a missing file does not by itself require an index refresh, so "no refresh ran" is a live and consistent explanation of the same green test.

## Relationship to the F1 record

F1 itself is REFUTED BY OBSERVATION, recorded in 2026-12-28-refresh-indexes-fingerprints-it-never-reads.md under "Annotation 2026-12-28 - F1 refuted by observation". This record is separate because its subject is a different artifact: an existing test's evidential value, not the merge-loop behaviour.

The two records agree and are not in tension. The F1 refutation rests on a purpose-built test that observed a NEW inode in the index after an external replacement, which only a scan could have learned. This record explains why the pre-existing test at 655-656 could not have carried that weight on its own. ANNOTATED 2026-12-28 (count disambiguation) - "Not in tension" holds, and it is worth stating why, because both records contain a sentence about an expected count of 2 and the valuations are opposite. The 2 in this record is the PRE-EXISTING test at tests/test-server-component.cpp:655-656, where 2 is the CORRECT outcome. The 2 in the F1 record's Limits item (a) is the NEW purpose-built scenario-2 test, where 2 is what the DEFECTIVE behaviour would have produced and 1 is correct. Different artifacts, different index populations, opposite polarity. See the annotations at both of those sites.

## What this record does NOT say

- It does not say the test is broken or that it should change. No such request is made and none is authorized.
- It does not say F1 was confirmed. F1 is refuted. See the F1 record.
- It does not claim the tests are committed, pushed or deployed. ~~They are not.~~ ANNOTATED 2026-12-28: superseded as of a point in time. The tests are committed as 180d9fc74f3c1aa1050ef9122f0bdcf6f7508f85 and were not pushed at the time of that annotation. Not deployed still stands. See 2026-12-28-second-instance-convergence-blamed-on-flock-refuted.md for the point-in-time state.
- It does not claim any behaviour was measured beyond the counts and inode values quoted in the two records.

## Why this is outside scope, restated

Recordkeeping only. This segment edited documentation under tech-debt/ and nothing else. No product file was edited, no test file was opened, nothing was built, no test was run, no git write was performed, and no investigation was undertaken.
