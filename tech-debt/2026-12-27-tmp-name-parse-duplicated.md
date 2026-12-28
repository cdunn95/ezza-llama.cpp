# The tmp-name parse logic is duplicated in two places

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, `is_file_name_tmp()` and the janitor's own-tag detection, which independently re-implements the trailing-numeric-dot-part strip and additionally compares against current_pid()
- Confidence: confirmed
- Observed evidence: Confirmed by reading.
- Likely impact: Any change to the tmp name format must be applied at both sites or tmp files are misclassified as cache files. A refactor hazard, not a current defect.
- Why outside scope: It is a duplication observation. The planned temp-file liveness design requires the change applied at both sites but does not remove the duplication.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
