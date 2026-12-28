# new warning on new code: ignoring attributes on template argument 'int (*)(FILE*)'

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7. Surfaced on the build of 2026-12-28, the first build of a large change to tools/server/server-cache-disk.cpp.
- Affected path / symbol: tools/server/server-cache-disk.cpp:292:57, the declaration `using file_ptr = std::unique_ptr<FILE, decltype(&fclose)>;`
- Confidence: The warning itself is CONFIRMED - it was emitted by the compiler, not inferred, and the diagnostic is quoted verbatim below. Its PERSISTENCE is UNKNOWN and its SIGNIFICANCE is UNKNOWN. Its CAUSE was not investigated by anyone and is unknown. The recorder did not investigate and draws no conclusion beyond what is stated here.
- Observed evidence: Transcribed verbatim from the build report, as supplied by the orchestrator and unverified by the recorder.
  Diagnostic, verbatim:
      /home/cdunn/projects/llama.cpp/tools/server/server-cache-disk.cpp:292:57: warning: ignoring attributes on template argument 'int (*)(FILE*)' [-Wignored-attributes]
        292 | using file_ptr = std::unique_ptr<FILE, decltype(&fclose)>;

  Context supplied with it, also as supplied and unverified by the recorder:
  - The typedef at that line is new to this change. The file compiled with ZERO warnings in the three immediately preceding successful builds of it, so this warning is new relative to recent history.
  - The build that emitted it FAILED for an unrelated reason, stopping on a separate compile error. The warning was emitted before the failure.
  - Because the build stopped, the warning has NOT been re-observed since, and it is UNKNOWN whether it survives the pending correction to that file.
- Likely impact: Stated cautiously, because significance is not established. This codebase's build discipline treats a clean compile as the baseline, and a new warning on new code is a deviation from that baseline. Whether it indicates anything substantive is NOT established and was not investigated.
- Why outside scope: The assignment in flight is a functional correction to the same file. Fixing an unrelated warning was not requested, and the owner has not authorized warning cleanup.
  General: This is an incidental finding surfaced during the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
- Concurrency note, so this record is not misread: a senior engineer owns tools/server/server-cache-disk.cpp and .h and is expected to edit them to fix the compile failure. The recorder did NOT open either file for this record. The line number, the declaration text and the surrounding claims are transcribed as supplied and may no longer match the file once that correction lands. Treat the line reference as a point-in-time pointer, not a current fact.

Recorder's dedup note (2026-12-28, recording segment): checked every existing record in this directory by component and by symptom before creating this file. No existing record covers this warning, its flag, or its subject matter. The keyword sweep covered: ignored-attributes, Wignored, unique_ptr, deleter, FILE*, fclose, file_ptr, "template argument", and a general sweep for "warning". No record matched -Wignored-attributes, unique_ptr, deleters, FILE* handles or a new-code build warning.

The nearest record is 2026-12-28-server-models-router-side-capture-warning.md, and it is a DIFFERENT issue that was deliberately NOT merged here: that record covers "capture of variable 'router_side' with non-automatic storage duration" at tools/server/server-models.cpp:1849, a different flag, a different file, and a different attribution - it is CONFIRMED pre-existing and latent, where this warning is reported as NEW on new code. The only thing the two share is that each breaks the zero-warnings baseline, which is the project's standing concern rather than a shared root cause.

A new file was created rather than an append.
