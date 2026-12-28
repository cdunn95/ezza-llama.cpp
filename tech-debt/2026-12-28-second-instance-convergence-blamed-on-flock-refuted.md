# A second in-process disk cache instance was said to be unable to converge because of flock; the lock is per-scope and is released, and the convergence it was blamed for missing is already covered by two existing tests

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV / prompt-cache disk workstream. The author of two new convergence tests stated a reason the second instance could not be made load-bearing. That reason was carried forward, including into records and into a commit message. An independent read-only assessment found the premise true and the conclusion wrong. This record corrects it.
- Affected path / symbol: tests/test-server-component.cpp, the two new convergence tests. tools/server/server-cache-disk.cpp, the constructor lock scope and the symbols refresh(), refresh_if_dir_changed(), janitor(), write_job_to_disk(). NEITHER FILE WAS OPENED BY THE RECORDER. Both are named as supplied by the assessment. No line numbers were supplied.
- Confidence: CONFIRMED as a faithful transcription of an independent read-only assessment. NOT EXECUTION-VERIFIED. The assessment built and ran nothing. The recorder ran nothing, opened no product file and opened no test file. Nothing in this record is a measurement. Read every claim as reading-based.
- Observed evidence: transcribed as supplied from the assessment, quoted verbatim below. The recorder did not re-derive any of it and did not check it against the tree.
- Likely impact: The wrong reason was recorded as the explanation for a coverage gap that does not exist. Left uncorrected it has three costs. It hides the real gap, which is unbounded-runtime behaviour and is unproven. It invites a future engineer to build a test that cannot fail for the reason it names. And it points a future test at flock as the hazard when the actual flake source is directory mtime granularity.
- Why outside scope: correcting a technical claim in documentation is not a product change, and this record asks for no code change and no test change. The commit message that carries the misdiagnosis cannot be corrected from this segment, because no git write of any kind was authorized here. Recorded as a limitation, not as a task.
  General: This is an incidental finding surfaced during the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## The misdiagnosis, verbatim

Supplied by the author of the two new tests, and carried forward into records and into a commit message:

> "I could not confirm whether a second in-process server_prompt_cache_disk acquires the directory lock
> at construction. refresh() runs ONLY if the lock was acquired, and flock on two separate fds in one
> process conflicts. So disk_b's constructor view may legitimately be empty."

The premise in that reasoning is correct. The conclusion drawn from it is wrong.

## The correction, verbatim

Supplied by the independent read-only assessment:

> "The claim 'disk_b's constructor view may legitimately be empty [because flock conflicts]' is wrong.
>  By the time disk_b is constructed, disk_a has already released the lock. disk_b acquires it and
>  refresh() runs.
>
>  The actual reason disk_b is decorative is mundane: in both new tests BOTH INSTANCES ARE CONSTRUCTED
>  WHILE THE DIRECTORY IS STILL EMPTY, and nothing ever prompts disk_b to re-scan afterwards."

So the flock reasoning was not a wrong reading of flock. It was a right reading of flock applied to a
timeline in which the lock was already gone.

## The mechanism

Quoted by the assessment:

> The lock is taken and RELEASED per scope, not held for the object lifetime. In the constructor the
> scope is an explicit inner block that ends before the rest of the constructor runs:
>
>   {
>       // the guard closes the lock at the end of this block, the rest of the constructor runs
>       // without it: it must not be held across the setup below
>       dir_lock_scope dir_lock(lock);
>       if (!dir_lock.acquired()) { ... } else { refresh(); }
>   }

dir_lock_scope acquires in its constructor and releases in its destructor. It is taken again per
operation in janitor(), write_job_to_disk() and the dedup check, each in its own scope.

The flock premise itself is CORRECT, and the assessment says so explicitly:

> "flock locks bind to the open file description, so two descriptors from separate open() calls in one
> process do conflict."

Record both halves together. Dropping the correct premise would be as misleading as keeping the wrong
conclusion. Replicas in separate processes contend on this lock exactly as described; the error was
only ever about the lifetime of the hold within one object's construction.

## The stronger finding: the coverage already exists

The assessment found that in-process multi-instance convergence is ALREADY COVERED by two passing tests
in the tree, and that both are load-bearing:

- test_server_prompt_cache_disk, block 5, the "shared" block: a second instance converges on the first's
  files, asserting disk_b.get_entries().size() == 2 after disk_b.save() and disk_b.flush().
- kv_body_disk_stale_unlink_removes_valid_file: builds disk_a, disk_b AND disk_c on one directory inside
  a forked child, and asserts cross-instance visibility of a replaced file by size and inode, including a
  third instance restoring it.

Supplied verbatim:

> "So 'a second in-process instance cannot converge because of flock' is refuted by passing tests already
>  in the tree."

This is the half that matters most, and it is the half most likely to be lost. The gap the misdiagnosis
was blamed for is not a gap. Convergence of one instance's index onto files another instance wrote or
removed is already asserted, in two tests, by assertions that would fail if convergence stopped working.

## What a future test must avoid: the real flake source

The assessment named the actual flake risk, and it is NOT flock:

> "Directory mtime granularity is the real one. refresh_if_dir_changed() compares the directory mtime
>  against dir_mtime. A change landing in the same tick is absorbed... Any test that prompts a refresh
>  through load() or has_better() (both route through refresh_if_dir_changed()) inherits this flake.
>  AVOID IT by forcing the refresh through save() + flush(), which reaches the unconditional refresh()
>  in writer_loop()."

Recorded as a hazard for anyone writing the next test in this area. A test that refreshes through
load() or has_better() can pass or fail on tick alignment rather than on the behaviour it names.

## The fork trap

Supplied verbatim, as a trap for anyone forking:

> "flock locks bind to the open file description, and fork() shares it. If the parent already holds the
>  directory lock at fork time, the children inherit that lock rather than conflicting on it. Each
>  child must construct fresh objects after the parent has released, or the test silently measures
>  nothing."

This is the one place where the flock fact does have a testing consequence, and it is the opposite of
the misdiagnosis: not "two instances cannot coexist" but "children may inherit the lock and therefore
prove nothing". Note that kv_body_disk_stale_unlink_removes_valid_file, named above as load-bearing,
does construct inside a forked child. Whether its construction ordering avoids the inherited-lock case
was NOT established by the assessment and was not checked by the recorder. Marked UNKNOWN.

## What no test can prove: the important limitation

Supplied verbatim. The assessment called this the most important sentence in it:

> "It would not establish 'long sessions without manual cache deletion or restarts.' That criterion is
>  about unbounded runtime: fd and memory growth, eviction correctness over time, TTL behaviour,
>  staging-budget claim leaks, and behaviour across restarts. A test that forks four processes, each
>  writing one prompt and then refreshing, exercises none of that."

And, on what such a test would and would not reach: such a test

> "would not exercise the production server path at all - it constructs
> server_prompt_cache_disk directly, bypassing slot scheduling, handoffs and permits."

State this plainly whenever the multi-replica claim comes up. Convergence is covered. Long-session
reliability is not, and no in-process test can make it so, because the property is about unbounded
runtime rather than about any single interaction.

## Suggested documentation wording, recorded as supplied

The assessment suggested wording that separates what IS supported from what is NOT. Recorded verbatim
as a suggestion. It is not an authorized action and this segment did not apply it anywhere:

> "Four or more replicas sharing one on-disk prompt cache directory is supported by design: the
>  directory lock is taken and released per operation, not held for the object lifetime, so replicas
>  contend only while committing. Convergence of a replica's index onto files written or removed by
>  another replica is covered by tests. What is NOT covered by any test: reliability over long
>  sessions. Unbounded-runtime behaviour - fd and memory growth, eviction and TTL correctness over
>  time, staging-budget claim leaks, and behaviour across restarts - is unproven and would require a
>  soak or staging run against the live deployment, which is outside test scope."

## Repository state, AS OF A POINT IN TIME

The following is transient state. It was true at the moment of writing and is NOT a standing fact. Do
not read it as current without re-checking. An earlier brief to the recorder had said these tests were
not committed; that has since been overtaken.

- AS OF 2026-12-28, the two tests are COMMITTED as 180d9fc74f3c1aa1050ef9122f0bdcf6f7508f85, message
  "tests : cover shared-cache replacement and deletion convergence", 184 insertions, one file.
- AS OF 2026-12-28, they are NOT pushed. origin/master was c029cf0d11a595c280a3f62afd1f07e6b1407574 at
  the time of writing.
- AS OF 2026-12-28, no product code changed with them.
- Committed is not pushed, and pushed is not released or deployed. None of the last two is claimed here.

Which tests exactly that commit contains was not verified by the recorder. Mapping the commit to the two
tests named in this record is taken as supplied and is marked as not independently checked.

## What this record does NOT say

- It does not say flock is irrelevant. The flock premise is correct and is restated above.
- It does not say the two tests were run, passed, or were re-run for this record. Nothing was run.
- It does not say the coverage is sufficient for the long-session criterion. It says the opposite.
- It does not say anything was fixed. No product code changed and no test changed.
- It does not authorize editing a commit message, even though one carries the misdiagnosis. No git write
  was authorized in this segment.
- It does not claim the assessment's conclusion was checked against the source. It was not.

## Recorder's dedup note

Checked this directory before creating the file, 54 records present at the time of the search. Searched
on: flock, disk_b, disk_a, disk_c, second instance, another instance, third instance, cross-replica,
cross replica, in-process, two-process, decorative, constructor view, empty view, long session,
unbounded runtime, soak, refresh_if_dir_changed, has_better, writer_loop, dir_lock_scope, mtime
granularity.

No existing record has this misdiagnosis as its subject, so a new file was created rather than an append.
The nearest records were each checked and each covers a different thing:

- 2026-12-27-disk-cache-instance-contends-predecessor.md - a new instance contending with a predecessor
  still draining, impact stated as a possible startup stall. It concerns contention timing, not whether
  a second instance can converge, and it does not assert that convergence is impossible.
- 2026-12-28-refresh-indexes-fingerprints-it-never-reads.md - the F1 refutation. Its limit (c) says a
  test simulated the external replica in-process and so did not exercise real two-process contention,
  because two fds in one process contend on flock. That statement is about what a simulated test does
  not prove. It is not the claim that a second instance cannot converge, and it is not contradicted by
  this record.
- 2026-12-28-stale-skip-residual-cases.md - the refresh_if_dir_changed() detection limitation, which is
  the same mechanism this record names as the flake source, but recorded there as a product behaviour
  rather than as a testing hazard.
- 2026-12-28-janitor-cannot-force-an-index-rescan.md - janitor() cannot be used to force a rescan, and
  save() + flush() is the forced-refresh route. Same two symbols, different subject.

Cross-referenced rather than merged, so that no record is read as the whole story.

## Why this is outside scope, restated

Recordkeeping only. This segment wrote documentation under tech-debt/ and nothing else. No product file
was edited, no test file was opened, nothing was built, no test was run, no git write of any kind was
performed, no network request was made, and no investigation was undertaken. The correction is a
transcription of an independent assessment, not a finding this segment established.
