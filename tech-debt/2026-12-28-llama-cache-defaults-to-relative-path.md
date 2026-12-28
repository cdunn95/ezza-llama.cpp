# LLAMA_CACHE defaults to a relative path, so the suite re-downloads every model when run from the wrong directory

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Read-only investigation into whether the Python test suite could be run safely on this host.
- Affected path / symbol: tools/server/tests/utils.py, around line 200, in the LLAMA_CACHE resolution logic.
- Confidence: CONFIRMED, by reading the code. Not reproduced at runtime.
- Observed evidence: Confirmed by reading. If a preset sets `llama_cache` that value is used; otherwise, if LLAMA_CACHE is not in os.environ, the code defaults to the literal string "tmp". That is a RELATIVE path, resolved against the current working directory. The investigation found the real cache at tools/server/tests/tmp holding 835 MB across 48 .gguf files, which is only found because that is the directory the suite is meant to run from.
- Likely impact: Running pytest from any directory other than tools/server/tests/ creates a fresh empty cache there and re-downloads every model. Silent large downloads and disk consumption, plus a source of confusion about whether models are present at all.
- Why outside scope: Pre-existing test-infrastructure design, not caused by the current change set, and no named requirement depends on it.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

No existing record covered this. Checked by component (tools/server/tests/, test infrastructure) and by symptom (LLAMA_CACHE, relative path, working directory, model download, cache location) across all 39 records in this directory; no record mentions LLAMA_CACHE, utils.py, pytest or model downloads.
