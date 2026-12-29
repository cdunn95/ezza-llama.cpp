# server_prompt_cache::states has no visible mutex

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: The staging-memory investigation completed 2026-12-28, which concerned debt record 2026-12-28-d6-dram-under-charge-premise-refuted.md. A precise task identifier was not supplied to the recorder.
- Affected path / symbol: tools/server/server-context.cpp / the RAM cache class, symbol states.
- Confidence: SUSPECTED. NOT confirmed. The investigator did not verify whether an outer lock serialises these accesses, and this record does not establish that it does not.
- Observed evidence: Transcribed as supplied. states is a bare std::list with no mutex the investigator could find, and it is touched from:
  - the slot reuse path,
  - the extraction path, and
  - flush_new_to_disk / pop_oldest.
- Likely impact: A potential data race. The staging-memory change under consideration alters WHEN a reference count changes, so it is worth a look by whoever owns that file.
- Why outside scope: PRE-EXISTING, outside the investigating engineer's ownership, and not investigated.
  General: This is an incidental finding surfaced during the staging-memory investigation. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Limits on this record, stated plainly

The word "no visible mutex" is doing real work here and must not be upgraded. The investigator could not find a mutex; that is NOT the same as proving none exists. An outer lock could serialise all three access paths and make this a non-issue. Confirming or refuting that requires reading the callers of every one of those paths, which was not done.

No race has been observed. No crash, corruption or test failure is attached to this record, and none may be inferred from it.

## Why it is recorded now despite being uninvestigated

The staging-memory change alters WHEN a reference count changes. That makes the access pattern above more concurrent in time than it was, so a latent ordering assumption is more likely to be exercised. It is recorded as a pointer for the owner of server-context.cpp, not as a finding about a defect that exists.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on the states member, on mutex protection of the RAM cache state, and on data races in the prompt cache. Searches covered states, "data race", unsynchronised, thread-safe, server-context.cpp and std::list. No existing record covers this symbol or this question.

The nearest neighbours, all different subjects and deliberately not merged:
  - 2026-12-28-cache-disk-size-reads-entry-list-without-mutex.md is the closest by shape - an unlocked container access suspected of being a race, also recorded as conditional. But it concerns size() reading the DISK cache ENTRY LIST in server-cache-disk.cpp, not the states list in the RAM cache class. Different symbol, different file, different access path.
  - 2026-12-27-file-lock-double-hold-test-false-confidence.md concerns an internal mutex mtx and a test that documents its opposite as a guarantee. Different component, and its subject is test adequacy.

A new file was created rather than an append, because no existing record has this symbol or this question as its subject.
