# pre-existing compiler warning, capture of router_side with non-automatic storage duration

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-models.cpp:1849.
- Confidence: CONFIRMED as pre-existing and latent, not introduced by the current work. Verified by the engineer against git show HEAD and by confirming the file was not compiled in the earlier build.
- Observed evidence: Transcribed verbatim from the build report.
  Warning: "/home/cdunn/projects/llama.cpp/tools/server/server-models.cpp:1849:23: warning: capture of variable 'router_side' with non-automatic storage duration"
  Attribution: "server-models.cpp is unmodified (git status --porcelain on it is empty) and the symbol exists at HEAD (git show HEAD:... lines 1842, 1849, 1852). It was not compiled in the previous build - grep -c 'server-models' /tmp/opencode/build.log returns 0 - so this warning was latent, not introduced. Baseline was zero warnings; this build has one, and it is pre-existing code in a file I do not own."
- Likely impact: Capturing a variable with non-automatic storage duration - a static or thread_local - by reference in a lambda is a lifetime hazard. Whether it is actually unsafe here was not investigated. The warning also breaks the "zero warnings" baseline this project has been tracking.
- Why outside scope: The file is unmodified by this work and outside the patch ownership. The engineer explicitly did not investigate further.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
