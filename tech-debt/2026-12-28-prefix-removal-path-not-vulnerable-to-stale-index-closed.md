# CLOSED negative result: the write-side prefix-removal path is NOT vulnerable to a stale index

- Date: 2026-12-28
- Status: CLOSED - negative result, recorded to stop re-investigation. This is NOT open debt and requests no work. Do not "fix" the prefix-removal path on the strength of the review comment described below.
- Originating task: Design work on the cache-disk change set, in which a senior review returned four confirmed defects (D1-D4). This negative result came out of that design work. A precise task identifier was not supplied to the recorder.
- Affected path / symbol: tools/server/server-cache-disk.cpp, the prefix-removal path inside write_job_to_disk(). Contrasted with janitor() in the same file.
- Confidence: CONFIRMED by reading, with an exhaustive call-site search.
- Recorded to prevent: a future engineer spending a segment "fixing" a path that is already correct.

## The claim under test

A reviewer asserted that the write-side prefix-removal path in write_job_to_disk() "should likewise not treat a failed refresh as a valid fresh view", implying that it could unlink healthy files from a stale index.

The claim was investigated and is REFUTED.

## The refutation, established by reading the code

- write_job_to_disk() NEVER CALLS refresh(). An exhaustive search found refresh() referenced at exactly five sites in the file plus its own recursive rescan, and the writer's batch refresh happens in writer_loop() before the batch, not inside the write.
- The prefix victims are read from entries, whose last refresh was by writer_loop() or by a read-path refresh. So the STALENESS IS REAL. This part of the reviewer's intuition is correct.
- But the CONSEQUENCE is not. Every prefix victim goes through remove(name, identity), which:
    (i)   returns absent when the name is not in the index,
    (ii)  returns kept when the index identity does not match the expected identity, and
    (iii) RE-READS THE ON-DISK identity and returns kept on mismatch before unindexing.
- Therefore a stale index can produce only (a) a MISSED prefix cleanup - a file exists on disk that the index does not know about - or (b) a no-op removal of a file already gone.
- It CANNOT unlink a file that is not the one the index describes.
- NO CHANGE TO THE PREFIX PATH IS WARRANTED.

## The contrast that makes this worth recording

In janitor() a stale index IS destructive, even though remove() there also succeeds correctly.

The difference is that the janitor's defect is in VICTIM SELECTION, not in removal. A stale index inflates occupied, so the eviction loop removes MORE healthy, non-in-use files than the size limit requires, and every one of those removals succeeds because the identity genuinely matches.

**remove() protects the FILE; it does not protect the DECISION.**

The prefix path's victim set is not derived from a stale occupancy figure, so the same protection is sufficient there. That is the whole reason the two paths differ, and it is the reusable lesson.

## The refresh() caller table established by this work

Seven consumption sites, of which exactly ONE is destructive (the janitor). The other six discard the result and are either read-only index queries or non-destructive write paths.

This table is recorded here because it is the evidence behind the conclusion above, and because it bounds the exposure: only the janitor can turn a stale index into a destructive outcome.

## Impact of recording this

Prevents a future segment from "fixing" a path that is already correct, and preserves the distinction between protecting a file and protecting a decision, which is the reusable lesson.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record covering the refresh() caller table, the janitor's stale-index exposure, or the prefix-removal path's safety, before creating this file. Searches covered "consumption site", "caller table", "exactly five sites", "stale index inflates", "inflated occupied", "protects the file", "protects the decision" and "re-reads the on-disk". NONE of those matched any existing record, so no record was appended to and a new file was created.

The nearest neighbours, all different subjects, deliberately not merged:
  - 2026-12-28-cache-disk-load-cannot-distinguish-stale-index-from-missing-file.md concerns load()'s RETURN VALUE not being a diagnosis when the index is stale. It is about what load() can conclude, not about whether a stale index can cause a destructive removal, and it does not contain the caller table.
  - 2026-12-28-conditional-refresh-rejected-read-path-invisibility.md records that a proposal to make the writer-loop and janitor refresh() calls conditional was rejected by its own author. It mentions stale occupancy in passing, as one reason for the rejection. It is about a rejected optimization, not about the prefix path, and it does not classify the seven consumption sites by destructiveness.
  - 2026-12-28-stale-skip-residual-cases.md concerns directory-mtime invalidation holes in refresh() and refresh_if_dir_changed(). A different mechanism: whether a change is DETECTED, versus what a stale index can CAUSE once it exists.
  - 2026-12-27-jobs-pending-size-priced-before-tmp-exists.md and 2026-12-28-tmp-max-age-under-charges-live-slow-writer.md both concern the janitor's occupied accounting, but each is about a specific under-count source, not about staleness-driven over-removal.

Note on provenance: every technical statement in this record is transcribed as supplied from the design work. The recorder did not open tools/server/server-cache-disk.cpp in this segment and did not re-run the call-site search. The "exactly five sites" and "seven consumption sites" figures are the supplied design work's findings, reported here as given.
