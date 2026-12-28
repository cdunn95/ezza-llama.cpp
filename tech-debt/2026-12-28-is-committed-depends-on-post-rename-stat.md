# validated DEPENDS ON stat() SUCCEEDING AFTER A COMMIT, so is_committed() can return false for a committed file

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol write_job_to_disk(), the `entry.validated = committed_identity_valid` assignment at line 1724, the `committed_identity_valid` initialisation at line 1705, and `file_identity_from_path()` at line 327 (plain stat() on POSIX, lines 345-349). Consumed by the restored `is_committed()`, whose predicate is name match AND not suspect AND validated.
- Confidence: CONFIRMED as to the MECHANISM, by two independent readings of the code. The IMPACT is LIMITED and its LIKELIHOOD is UNKNOWN. Nobody has observed a failing stat() after a successful rename, and no test exercises that path.
- Observed evidence: Two independent agents reported the same mechanism. Neither investigated it further. Transcribed verbatim.

  Source 1, an independent code reviewer:
  "Low: INC-B-1 - post-rename stat failure changes is_committed() results.
   write_job_to_disk() sets entry.validated = committed_identity_valid at
   server-cache-disk.cpp:1724. Therefore a successful rename followed by a failed
   stat produces an indexed entry for which the restored is_committed() returns
   false, whereas the HEAD version returned true.
   This does not affect the normal successful-write test paths, and there are no
   production callers. It is nevertheless a concrete error-path difference from
   the requested behavioral equivalence."

  Source 2, a build-and-test session:
  "the validated value on the write path depends on stat() succeeding at
   server-cache-disk.cpp:1705, and if that ever fails an entry is indexed with
   validated == false and is_committed() returns false for it. I recorded it here
   rather than investigating, since it is outside what I was asked to test."

  Source 2 also confirmed the mechanism by reading, verbatim:
  "committed_identity_valid comes from line 1705:
   const bool committed_identity_valid = file_identity_from_path(path, committed_identity);
   where file_identity_from_path() at line 327 is a plain stat() on POSIX (lines
   345-349), not a CRC read. After a successful commit the file exists, so stat()
   succeeds and validated becomes true."

- Context that makes this a real difference rather than a restatement of existing behaviour:
  - A method is_committed() had been REMOVED from this class because it let flush_new_to_disk() erase RAM state based on a stale index, which silently dropped snapshots. It has since been RESTORED as an observation-only method whose predicate is name match AND not suspect AND validated.
  - Before removal, the predicate at HEAD was name match AND not suspect. It did NOT include validated. So adding the validated term introduces a genuine behavioural difference on an error path.
  - The reviewer states there are currently NO production callers of the restored method; its only callers are in tests/test-server-component.cpp. That materially limits the impact today but does not remove the difference, and a future caller would inherit it.
- Likely impact: On the error path where a commit's rename succeeds but the following stat() fails, an entry is indexed with validated == false. The restored is_committed() then reports false for a file that is in fact committed. Today only tests call it, so the practical effect is a confusing test failure rather than data loss. A future production caller treating is_committed() as proof of durability would see a false negative.
- Why outside scope: The assignment in flight is a separate correction to the same file. Handling this error path was not requested, the reviewer rated it Low, and the owner has not authorized changes to it.
  General: This is an incidental finding surfaced during the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
- Concurrency note, so this record is not misread: a senior engineer owns tools/server/server-cache-disk.cpp and .h and may be editing them. The recorder did NOT open either file. Every line number above is transcribed as supplied by the two reporting agents and may already have shifted. Treat them as point-in-time pointers, not current facts. The mechanism statement, not the line numbers, is what the two agents confirmed.

Recorder's dedup note (2026-12-28, recording segment): checked every existing record in this directory before creating this file. No existing record covers this component and symptom. The keyword sweep covered: is_committed, validated, post-rename, stat(), file_identity_from_path, committed_identity, commit path, rename succeeds, flush_new_to_disk, "stale index", "silently drop", INC-B, "behavioral equivalence", "observation-only", RESTORED. is_committed returned no match anywhere in the directory, and neither did file_identity_from_path or post-rename.

The nearest record is 2026-12-27-remove-identity-guard-size-only.md, and it is a DIFFERENT issue that was deliberately NOT merged here: that record is about the size-only identity guard in remove(), a removal-side precision question, where this is about the validated flag written on the write/commit path and consumed by is_committed(). Both touch identity on the cache-disk paths, but they share no symbol, no mechanism and no consequence.

No other record mentions is_committed(), the validated flag, or a post-rename stat. A new file was created rather than an append.
