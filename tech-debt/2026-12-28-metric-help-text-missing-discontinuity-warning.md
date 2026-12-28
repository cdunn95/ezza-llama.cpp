# the exposed metric help text for n_evictions carries no discontinuity warning

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-task.cpp, the metric registration around line 1753-1755, help string "Disk prompt cache: Number of files removed to stay under the size limit".
- Confidence: CONFIRMED. The engineer read the registration site and could not edit it because the file is outside the patch ownership.
- Observed evidence: Transcribed verbatim from the implementing engineer's sweep.
  Registration line: "prompt_cache_disk_evictions_total", "Disk prompt cache: Number of files removed to stay under the size limit",
  Engineer's statement: "The wording is not false - if anything it is now *more* accurate than at HEAD, since the counter really does count files removed. But it carries no discontinuity warning, so anyone reading only /metrics output has no way to learn the number changed meaning. I could not edit it."
  Context (so this is not misread): the SOURCE comment in tools/server/server-common.h HAS been corrected and DOES carry the warning. Verbatim from the applied edit: "prompt_cache_disk_evictions_total CHANGED MEANING here. It used to count every file the evict pass selected, whether the unlink worked or not, so the same run now reports a LOWER number whenever any victim is absent, already gone, kept or fails. A dashboard, an alert threshold or a test carrying the old number reads a regression that is not one." So the fact is recorded in the source. What is missing is the warning at the place an OPERATOR actually reads - the /metrics help string.
- Likely impact: An operator or dashboard reading /metrics sees the help text, has no indication the counter's meaning changed, and interprets a lower number as a regression. The source comment does not help them because they never read the header.
- Why outside scope: tools/server/server-task.cpp is outside the authorized patch set for this work. The owner was asked and has directed that this be tracked as debt rather than fixed in this change set.
- Owner direction: The owner was informed of this finding and instructed on 2026-12-28 to track it as tech debt rather than fix it in the current change set.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
