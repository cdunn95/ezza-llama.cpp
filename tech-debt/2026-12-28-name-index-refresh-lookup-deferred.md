# refresh() looks up each discovered file by a linear scan of the entry list, so its cost is quadratic in the number of cache files

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Scoped as "Name index (Phase 4 ITEM 3)" against HEAD b0ea235213acd12a812812f1146616c048e3fa905dd. The item was scoped, priced and DEFERRED, not implemented.
- Affected path / symbol: tools/server/server-cache-disk.cpp, server_prompt_cache_disk::refresh(), the per-file lookup inside the fs::directory_iterator(dir) scan loop: std::find_if(known.begin(), known.end(), ...) matching cur.name == entry.name && same_file_identity(cur.identity, entry.identity), at about lines 526-529 as of the time of writing. Line numbers are point-in-time.
- Observed evidence: CONFIRMED by scoping against HEAD, by reading. Not measured.
  The scoping agent's verdict, verbatim:
  "Name index (Phase 4 ITEM 3): DEFERRED. Medium effort, its map must stay atomic with every entry mutation, CPU-only benefit, N unknown."
  The underlying cost the item would remove, as scoped:
  "refresh() is O(N^2)" - the scan looks up each discovered file in the existing entry list by name, so cost scales with the square of the number of cache files.
  Shape verified by the recorder in the current source, point-in-time: refresh() iterates the directory, and for each name that passes is_file_name() runs one std::find_if over the known entry list on name plus physical identity, then erases the match. One linear pass per discovered file gives the quadratic total. N is the number of cache files in the shared directory.
- Confidence: CONFIRMED by scoping against HEAD, by reading. NOT measured - N is unknown in the owner's deployment and nobody has counted the cache files in it.
- Likely impact: refresh cost grows quadratically with the cache file count. In a deployment with 4 or more replicas sharing one cache directory this is CPU overhead only. It does not cause incorrect eviction, data loss, or unbounded growth.
- Why outside scope: it is a performance optimisation, not a correctness defect. It requires a map that must stay atomic with every entry mutation, so it touches every mutation path rather than being contained. The owner has not authorized it.
  General: This is an incidental finding surfaced during the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): searched this directory for name index, refresh complexity, O(N^2), quadratic, linear name lookup, name lookup, refresh performance, "by name", and by component (tools/server/server-cache-disk.cpp, refresh()). Two near matches, both different issues, neither merged:
  - 2026-12-28-refresh-indexes-fingerprints-it-never-reads.md concerns the SAME find_if loop but a different symptom: it records that the branch copies the fp_* fingerprint fields from the old entry without rereading the file. It says nothing about scan cost, complexity or a name index.
  - 2026-12-27-prefix-dedup-o-n-under-both-locks.md is a different loop entirely: write_job_to_disk() running get_common_prefix() over the entries under the mutex and the directory lock. Not refresh(), not a name lookup.
No existing record covers the refresh() scan cost or a name index, so a new file was created rather than an append.

## ADDENDUM 2026-12-28 - the "N is unknown" premise is now FALSE

Appended by a recordkeeping session on 2026-12-28. No product file, test, build, test run or git operation was performed for this addendum. The recorder did not open any source file in this segment; everything below is transcribed as supplied. Nothing above was deleted or reworded, and the Status line is unchanged. This record exists so a future segment does NOT re-investigate the N question.

- N is approximately 55 to 56. This is now KNOWN and is no longer unknown.
- Source of that figure, as supplied: measured from the owner's own production log lines already transcribed in 2026-12-28-disk-prompt-cache-near-limit-with-unobserved-eviction.md, which print `n_usable` plus the count of other-model files. Those two lines read "38 prompts, 17 files of other models" and "9 prompts, 47 files of other models", i.e. 55 and 56.
- N is also readable LIVE, with no code change, from the Prometheus gauge `llamacpp:prompt_cache_disk_files` at `/metrics`, emitted from `cache_disk.n_files`, which `get_stats()` sets to `entries.size()`.
- At that N the quadratic reconciliation cost is a MINORITY of refresh cost. This is the direct consequence for the deferral reasoning in this record: the cost this record priced is real but is not the dominant term at the deployment's actual scale.
- The segment was closed with NO IMPLEMENTATION.
- The design that remains available is recorded separately as 2026-12-28-refresh-local-index-design-available-option.md. It is deliberately SMALLER than the member-level index this record contemplated - a `refresh()`-LOCAL map, which does not touch the mutation paths. The member-level index described above is explicitly NOT recommended.

Recorder's note on record numbering: the ordinal "#36" in the assignment that directed this addendum does not match this file's position in the current alphabetical ordering of this directory. The target was resolved by content instead - this is the only record in the directory asserting that N is unknown - and the addendum's own cross-references (the member-level index, the refresh()-local design, the production log lines) all resolve here. Flagged so the mismatch is not read as a mis-filed addendum.