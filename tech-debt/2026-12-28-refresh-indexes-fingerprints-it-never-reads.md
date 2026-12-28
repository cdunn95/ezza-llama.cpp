# refresh() indexes fingerprint fields it never reads from the file

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Implementation of a dedup-gate fix in the persistent prompt cache.
- Affected path / symbol: tools/server/server-cache-disk.cpp, function server_prompt_cache_disk::refresh(), the branch under the comment "the header of a known, validated file is not read again".
- Confidence: CONFIRMED as behaviour. NOT currently a defect.
- Observed evidence: Confirmed by reading. That branch looks up a previously known entry by name AND size and copies the entry's fingerprint fields (fp_valid, fp_tokens, fp_main, fp_drft, fp_checkpoints) from the old entry without opening the file. Name and size are not identity: another replica can commit different content under the same name and the same size.
  Qualifier, carried as given: after the dedup-gate fix landed in this same workstream, this is NO LONGER A DEFECT for the current consumer. The gate now confirms any dedup candidate against the file itself before skipping the write, so it no longer relies on these fingerprints being true. The finding is that a FUTURE consumer of these fields would inherit the same trap.
- Likely impact: Low today. A future reader or consumer that trusts the fp_* fields without re-reading the file would silently act on stale data.
- Why outside scope: The named requirement is satisfied without changing it, and making refresh() reread every known header would add per-entry file I/O to every writer batch, which the code deliberately avoids.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

No existing record covered this. Checked by component (tools/server/server-cache-disk.cpp, refresh()) and by symptom (fingerprint fields copied without a read, name-plus-size used as identity, stale fp_* data) across all 39 records in this directory. The nearest records address different symptoms: 2026-12-28-stale-skip-residual-cases.md is about directory-mtime scan suppression in refresh(), and 2026-12-27-remove-identity-guard-size-only.md is about the remove() unlink guard, not about the fingerprint fields.
