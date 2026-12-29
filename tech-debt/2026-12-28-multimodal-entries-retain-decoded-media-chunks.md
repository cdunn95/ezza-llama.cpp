# Multimodal cache entries retain fully decoded media chunks for the process lifetime

- Date: 2026-12-28
- Status: CLOSED - premise refuted, no change required
  Prior status, superseded 2026-12-28: "DEFERRED - requires explicit user dispatch". The premise this record was filed on is REFUTED. That prior wording is preserved VERBATIM inside "CORRECTION 2026-12-28" at the end of this file, labelled as the prior status. The Status line above is rewritten rather than merely annotated because it is the field a reader greps and scans, and a reader who stopped at DEFERRED would take away live work that does not exist.
- Originating task: UNKNOWN - the recorder was not supplied with a task identifier or scope statement for this finding. It was reported by an engineer working an active implementation segment on 2026-12-28. Where the supplied text names a neighbouring scope, that context is carried below rather than invented here.
  The supplied scope context is that the existing token-retention record scoped text-only retention, and a fix here would be a representation change, which is not authorized.
- Affected path / symbol: tools/server/server-common.cpp, symbol `server_tokens::deserialize()`; tools/server/server-common.h, member `map_idx_to_media`.
- Confidence: CONFIRMED as a code fact, by reading, as supplied. Impact UNCONFIRMED - it depends entirely on whether multimodal is in use, which is UNKNOWN. The recorder did not open either file in this segment.
- Observed evidence: Transcribed as supplied.
  `deserialize()` calls `mtmd_input_chunk_load()` per media key and stores the resulting `input_chunk_ptr`. The disk cache holds one `server_tokens` per entry indefinitely.
  Both files are CLEAN against HEAD `5165f1e135a87a3caaa90470dcc4a276086af745`, so this does not rest on in-flight work. The code fact is not an artefact of uncommitted changes.
- Likely impact: RAM growth with cached prompt count, dominated by decoded media, orders of magnitude above the 4-bytes-per-token figure the existing token-retention record cites. This is stated as the genuine long-session growth vector in this subsystem. The magnitude is NOT measured, and whether it matters at all depends on the unknown multimodal usage question.
- Why outside scope: The existing token-retention record scoped text-only retention. This is a different mechanism, and a fix would be a representation change, which is not authorized.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on token-vector retention or media chunks. Searches covered map_idx_to_media, multimodal, mtmd, "decoded media" and deserialize. The only records matching "mtmd" were 2026-12-28-build-bin-accumulates-superseded-shared-object-generations.md and 2026-12-28-n-writing-increment-outside-loop-flush-suspected.md, neither of which concerns retention of decoded media. The retention record this corrects is 2026-12-27-index-retains-full-token-vector.md, which is scoped text-only; that record received an addendum in this same segment pointing here rather than being overwritten, because the two cover different mechanisms and the 4-bytes-per-token figure is accurate for the text-only case. A new file was created rather than an append.

Explicit unknowns carried: whether multimodal is used at all in the owner's deployment, and the size of a decoded media chunk. Neither was established in this segment and neither is estimated here.

## CORRECTION 2026-12-28 - PREMISE REFUTED. Retained decoded media per disk entry is ZERO.

Appended by a recordkeeping session on 2026-12-28. No product file, test, build, cmake, make, ninja, ctest, git write or any other operation outside tech-debt/ was performed for this correction. The recorder did not open any source file in this segment and re-investigated nothing; every technical statement below is transcribed as supplied by the senior investigation that refuted the premise. Nothing above this section was deleted, reworded, struck through or reordered.

LINE NUMBERS ARE POINT-IN-TIME AND UNRELIABLE. They were read from a working tree that other engineers were actively editing. Do not treat any of them as current. The mechanism statements, not the line numbers, are the durable part.

### Status

CLOSED - premise refuted, no change required.

Prior status, preserved VERBATIM as the dispatcher directed on 2026-12-28:

    - Status: DEFERRED - requires explicit user dispatch

That line was this record's status from the moment it was filed until this correction landed. It is reproduced here, indented and labelled, so that the history is not lost and so a reader who saw DEFERRED can see both states. The Status line at the top of the file now reads CLOSED. Both instructions are satisfied at once: an unambiguous status for anyone scanning or grepping the field, and full preservation of history for anyone who needs it.

The title of this record and its "Likely impact" line assert that multimodal (image or audio) entries in the persistent disk cache retain FULLY DECODED media in RAM for the process lifetime, one copy per cached entry, making it the dominant long-session memory growth vector. THAT PREMISE IS WRONG.

Disk cache entries retain media METADATA AND PLACEHOLDERS, not decoded buffers.

RETAINED DECODED MEDIA PER DISK ENTRY IS ZERO.

That is a CODE-VERIFIED conclusion, drawn from the documented save/load contract. It is NOT an estimate, NOT a measurement and NOT an extrapolation from a sample.

### The refuting evidence, recorded in full so the claim is not re-made

The point of listing all of it is that a future reader must be able to see WHY the premise failed, not merely that it did.

1. mtmd_input_chunk_save() explicitly documents the contract, in tools/mtmd/mtmd.h around lines 285-292: "only chunk's metadata will be saved, the actual image/audio data will not be saved" and "the loaded chunk will always be a placeholder."
2. server_tokens::serialize() calls that API. tools/server/server-common.cpp around lines 728-745.
3. mtmd_image_f32::serialize() deliberately OMITS the buf member, and deserialize() executes buf.clear(). tools/mtmd/mtmd.cpp around lines 128-166. The decoded pixel data is never written and never restored.
4. Audio deserialization resets source, and any track's media buffers go through the same placeholder deserialization. tools/mtmd/mtmd.cpp around lines 430-454.
5. Separately and INDEPENDENTLY: even in the RAM path, an active slot prompt does not carry decoded media for long. After media encoding the slot replaces the chunk with a placeholder via push_back_placeholder(). tools/server/server-context.cpp around lines 5174-5178 and 5444, which uses mtmd_input_chunk_get_placeholder(). tools/server/server-common.cpp around lines 683-695. So slot prompts, RAM-cache clones AND disk entries all carry placeholders in the normal path.
6. The in-memory disk index likewise contains placeholders. tools/server/server-cache-disk.cpp around lines 662-671.
7. Disk eviction erases the index entry and its metadata. tools/server/server-cache-disk.cpp around lines 979-1022. There is NO decoded-media RAM allocation to release, because there was never one held per entry.
8. Full decoded media DOES exist transiently, owned by request-side server_tokens and by any explicit clones of it, and is released when those owners are destroyed. That is REQUEST-lifetime, not cache-lifetime, and it is not what this record claimed.

Items 1 to 4 are the save/load contract and are the load-bearing ones. Item 5 is an independent line of attack on the same premise through the RAM path, and it holds even if the disk contract were somehow misread.

### The configured limits do not constrain decoded media here

LLAMA_PERSISTENT_KV_MB, LLAMA_PERSISTENT_KV_RAM_MB and LLAMA_ARG_CACHE_RAM do NOT constrain decoded media in disk entries, because that media is not present in them.

This conclusion is INDEPENDENT OF DEPLOYMENT TOPOLOGY. It does not depend on how many replicas run, where they run, or how the cache directory is shared. Changing the topology cannot make decoded media appear in a disk entry that never held any.

### Deployment topology, confirmed by the owner, recorded because it bounds future claims here

- ONE container, with model-dupe-max = 4. That is FOUR MODEL DUPLICATES INSIDE ONE SERVER PROCESS, not four separate containers.
- NOTHING ELSE writes to /kv-cache/. That directory is EXCLUSIVELY owned by the KV cache code.

Both facts were supplied by the owner and are recorded here so that any future claim in this area is scoped against the actual topology rather than an assumed one. Note in particular that "4 replicas" in earlier records in this directory does not describe this deployment.

### What was NOT established, recorded so this correction is not over-claimed

- Exact metadata sizes and active-request sizes were NOT measured. Tile counts, media dimensions, audio mel shapes and entry counts were not supplied to the investigation.
- Whether the DEPLOYED BINARY matches this source was NOT verified.

Neither of those supports the original claim, and neither refutes anything about it. They are gaps in the sizing picture, not gaps in the refutation. Do not read them as a residual exposure and do not read them as weakening the ZERO figure above.

### Why this matters beyond the record itself

This is recorded explicitly so the episode is visible rather than silently corrected.

The claim in this record was ESCALATED TO THE OWNER as a priority finding on the strength of this record, WITHOUT independent verification, and the owner was asked to make a DEPLOYMENT DECISION about it. The owner answered. That answer is now MOOT, because the question it was answering does not describe the code.

The reusable lesson is narrower than this one premise: a record in this directory that carries "CONFIRMED as a code fact, by reading" can still have an UNCONFIRMED impact built on top of it, and the escalation path treated the two as one. The original record did flag its own limits - it states its impact was UNCONFIRMED and depended on whether multimodal is in use - and that caution was correct. What was not correct was the mechanism itself.

### What is NOT to be done from this record

- DO NOT reopen or re-investigate the mechanism. It is settled.
- DO NOT propose a fix. The investigation concluded that NO CHANGE IS REQUIRED, and that no media cache bound, no disk reference and no eviction hook should be added, because each would address a mechanism that does not exist.
- DO NOT treat this as deferred pending fix. Its disposition is CLOSED, not "deferred".

Recorder's dedup note (2026-12-28, correction segment): this is a CORRECTION to the existing record above, NOT a new record, and no second file was created for this subject. Before appending, the recorder searched the directory for any other record repeating the refuted premise. Searches covered multimodal, mtmd, "decoded media", "decoded-media", "fully decoded", "decoded buffers", "decoded pixel", map_idx_to_media, media chunk, placeholder, retention and process lifetime. Exactly ONE other record repeats it, and the recorder was instructed to report rather than edit it: 2026-12-27-index-retains-full-token-vector.md, whose ADDENDUM 2026-12-28 "Correction (a)" states that map_idx_to_media "retains fully decoded media chunks for multimodal entries" and that a reader sizing retention from that record alone will "UNDERESTIMATE the multimodal case by a large factor". That sentence is now known to be false and should be read against this correction. The 4-bytes-per-token figure in that record is unaffected, since it is scoped text-only and was already accurate. The other two records matching "mtmd" - 2026-12-28-build-bin-accumulates-superseded-shared-object-generations.md and 2026-12-28-n-writing-increment-outside-loop-flush-suspected.md - do not touch this subject at all.
