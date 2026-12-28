# listening port equals the process id in the startup log lines

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: read-only check of the live log service after a deployment, 2026-12-28. The exact task identifier for that session was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: not identified. The log prefix "server_on_li" points at a listen-site log call, but no file:line was supplied and the recorder did not locate it.
- Confidence: CONFIRMED observed. Cause NOT determined; the checking session explicitly declined to guess and the recorder did not speculate.
- Observed evidence: Transcribed verbatim from the log, as supplied. The recorder did not re-derive it.
  "server_on_li: listening on http://localhost:48257" for process 48257
  "server_on_li: listening on http://localhost:39747" for process 39747
  In both observed cases the port number equals the process id.
- Likely impact: UNKNOWN. Possibly the port is derived from the PID, which would be a collision risk under PID reuse. The recorder did not confirm any derivation.
- Why outside scope: it is server startup behaviour unrelated to the cache change set.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): no existing record matches. Searches for "listening" and "localhost:" across the directory returned no hits before this record was created.
