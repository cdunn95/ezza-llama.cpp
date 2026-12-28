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