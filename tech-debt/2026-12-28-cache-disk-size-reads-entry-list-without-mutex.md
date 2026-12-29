# size() appears to read the entry list without holding the mutex

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: An active implementation segment in this repository, reported 2026-12-28 by an engineer working that segment. The exact task identifier for that segment was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbol size().
- Confidence: SUSPECTED. Never investigated. No failure was observed. Do not read this record as confirmed.
- Observed evidence: Transcribed as supplied. Reported during an earlier adjudication segment. size() was observed to read the entries container without holding the mutex, unlike get_stats() and refresh() which do. The recorder did not open the file in this segment and did not verify the asymmetry.
- Likely impact: If real, a data race on the entry list. The impact is stated conditionally because the condition was never tested.
- Why outside scope: Reported as suspected only, and the reporting engineer observed no failure and stopped there. Confirming it would require reading or instrumenting code outside the authorized recording scope.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): no existing record covers locking inside size() in tools/server/server-cache-disk.cpp. The nearest matches are about different locks or different symbols. 2026-12-27-read-path-directory-io-without-directory-lock.md is about the directory lock held around refresh() and refresh_if_dir_changed(), a different lock and different symbols. 2026-12-27-server-service-lock-never-closed.md is about a lock instance in server-service.cpp that is never closed. 2026-12-27-prefix-dedup-o-n-under-both-locks.md concerns holding order across two locks elsewhere. A new file was created rather than an append.
