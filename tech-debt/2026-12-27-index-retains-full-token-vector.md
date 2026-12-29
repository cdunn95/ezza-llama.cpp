# The index retains the full token vector for every entry

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.h, `server_prompt_cache_disk_entry::tokens`
- Confidence: confirmed
- Observed evidence: Confirmed. A `server_tokens` is moved in from the header by refresh() and retained for the process lifetime.
- Likely impact: RAM grows linearly with the cached prompt count, roughly 4 bytes per token plus overhead. A prefix-hash-only representation would cut it substantially.
- Why outside scope: A large representation change with no confirmed defect behind it. Section 11.2's "token metadata" requirement concerns access, which the planned index design satisfies.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## ADDENDUM 2026-12-28 - two corrections

Appended by a recordkeeping session on 2026-12-28. No product file, test, build, test run or git operation was performed for this addendum. The recorder did not open any source file in this segment; everything below is transcribed as supplied. Nothing above was deleted or reworded, and the Status line is unchanged.

Correction (a) - the impact figure is accurate but INCOMPLETE, and its silence is the defect in it. "Roughly 4 bytes per token plus overhead" is accurate for TEXT-ONLY entries. It is SILENT on `map_idx_to_media`, which retains fully decoded media chunks for multimodal entries. See 2026-12-28-multimodal-entries-retain-decoded-media-chunks.md, filed in the same segment. Anyone sizing retention from this record alone will UNDERESTIMATE the multimodal case by a large factor. This does not make the 4-bytes figure wrong; it makes it non-transferable to the multimodal case.

Correction (b) - the retained vector serves THREE distinct purposes, not one. The Likely impact line above implies the vector is retention overhead that a prefix-hash-only representation could drop. It cannot be dropped without removing a corruption check. The three uses are:
  1. Prefix comparison in `find()`.
  2. File validation in `read_header()`, which checks `entry.tokens.size() != header.n_tokens` and `make_name(compat, entry.tokens.get_hash()) != entry.name`.
  3. Prefix dedup in `write_job_to_disk()`.

Note recorded with it, because it bounds the exposure in one direction: SUSPECT entries retain NOTHING, because the crc, malformed and truncated error handlers all assign an empty `server_tokens()`. So the retention is not unconditional across all entries.

## CORRECTION 2026-12-28 - Correction (a) is partly FALSE. The multimodal cross-reference is withdrawn; the 4-bytes figure STANDS.

Appended by a recordkeeping session on 2026-12-28. No product file, test, build, cmake, make, ninja, ctest or git write was performed for this correction, and nothing outside tech-debt/ was touched. The recorder did not open any source file in this segment and re-investigated nothing; every technical statement below is transcribed as supplied. Nothing above this section was deleted, reworded, struck through or reordered - including the sentence in Correction (a) that this section withdraws in part.

### What stands and what does not

STANDS, untouched and unqualified:

- "Roughly 4 bytes per token plus overhead" is CORRECT for text-only entries, and this record's text-only figure is NOT corrected, NOT qualified and NOT withdrawn by anything below. Do not discard this record because of what follows. The defect this record was filed for - the index retaining the full token vector for every entry - is still open, and its status is unchanged.
- Correction (b) stands in full. The retained vector serves three distinct purposes, and it cannot be dropped without removing a corruption check.
- The note that SUSPECT entries retain NOTHING stands.

FALSE, and to be disregarded:

- The claim in Correction (a) that `map_idx_to_media` "retains fully decoded media chunks for multimodal entries".
- The warning that anyone sizing retention from this record alone will "UNDERESTIMATE the multimodal case by a large factor".

That warning is false and should be disregarded. There is no multimodal under-count to warn about, because there is no retained decoded media to under-count. Correction (a)'s framing of the 4-bytes figure as "non-transferable to the multimodal case" was pointing at a gap that does not exist.

### The corrected fact

RETAINED DECODED MEDIA PER DISK ENTRY IS ZERO.

Multimodal disk cache entries retain media METADATA AND PLACEHOLDERS, not decoded buffers. The multimodal case therefore does not inflate retention above the 4-bytes-per-token figure.

### Why it was wrong, briefly

The save/load contract does not carry decoded media:

- `mtmd_input_chunk_save()` saves metadata only, and the loaded chunk is always a placeholder. Documented explicitly in tools/mtmd/mtmd.h around lines 285-292.
- `mtmd_image_f32::serialize()` deliberately omits the `buf` member, and `deserialize()` executes `buf.clear()`. tools/mtmd/mtmd.cpp around lines 128-166.

LINE NUMBERS ARE POINT-IN-TIME AND UNRELIABLE. The mechanism statements, not the line numbers, are the durable part.

Full evidence, all eight items of it, lives in:

    /home/cdunn/projects/llama.cpp/tech-debt/2026-12-28-multimodal-entries-retain-decoded-media-chunks.md

Read that record's "CORRECTION 2026-12-28" section. It carries the refutation, the deployment topology the owner confirmed, and what the investigation did NOT establish. This record does not repeat it.

### Why the propagation happened - the reusable lesson

Correction (a) and the record it points at were written BY THE SAME SESSION, in the same segment. The addendum here was appended to direct a reader at the new multimodal record, and in doing so it carried that record's mechanism across as established fact. It was not independently verified, and it was not re-checked after the mechanism was later refuted.

So a claim that had never been verified outside a single session acquired a second citation within that same session, and the two records then read as mutual corroboration. They were not. One was the source; the other was an unverified restatement of it.

Two further points, recorded because they bound how much weight the lesson carries:

- This is the SECOND premise refutation in this directory. The first is 2026-12-28-d6-dram-under-charge-premise-refuted.md.
- In BOTH cases the refuting session had to hunt for dependants BY HAND. Nothing here records which records cite which, so a refutation does not reliably reach the records that repeated it. That is an observation about the recording convention, not a defect in product code, and this record proposes nothing about it.

### Status of this record

Unchanged: DEFERRED - requires explicit user dispatch. This correction withdraws one cross-reference inside Correction (a). It does not close the record, because the token-vector retention finding it was filed for is still open. A reader who greps the Status field should still read this as live debt.

Recorder's dedup note (2026-12-28, correction segment): this is a correction to an existing record, not a new record, and no file was created for it. The searches that located the stale claim covered decoded media, decoded-media, fully decoded, decoded buffers, decoded pixel, mtmd, multimodal and map_idx_to_media across the directory. Exactly one other record repeated the refuted premise, and it is this one. 2026-12-28-multimodal-entries-retain-decoded-media-chunks.md was corrected in the preceding segment and is not edited again here.
