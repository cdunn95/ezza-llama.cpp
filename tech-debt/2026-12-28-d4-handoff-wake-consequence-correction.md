# D4: the consequence framing was wrong - the cost is a stalled inference dispatch, not a late write

- Date: 2026-12-28
- Status: ~~D4: IN FLIGHT - disposition unknown. Do NOT read this record as saying the defect is fixed, approved, merged or rejected. See "Disposition" below.~~ SUPERSEDED 2026-12-28, outcome arrived: D4 is FIXED IN THE WORKING TREE - built, tested, and independently reviewed twice, both PASS. ~~It is NOT committed, NOT pushed,~~ ANNOTATED 2026-12-28: these two are FALSE, both commits are on origin/master. See "Annotation 2026-12-28" at the end of this file. NOT released, NOT deployed. See "Outcome 2026-12-28" and "Limits on this record" below.
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. D4 was carried as "condition-variable predicate tests only stopping, so notify_all() is ineffective", with a consequence description that turned out to be wrong. This record corrects the DESCRIPTION of the consequence. It does not correct, and must not be read as correcting, the STATUS of the defect.
- Affected path / symbol: tools/server/server-cache-disk.cpp - the writer loop's condition-variable predicate and wait. Related: server-queue.cpp, symbols queue_handoff(), server_queue::defer_if_handoff(), run_handoff(), handoffs_in_flight(); server-cache-disk.h and common/common.h for idle_seconds.
  ALL LINE NUMBERS CITED ANYWHERE IN THIS RECORD ARE POINT-IN-TIME AND UNRELIABLE. The writer-loop file was being edited by another engineer at the time this record was written and the recorder did not open it. Do not treat any cited line as current.

## The defect as carried (unchanged by this record)

The condition-variable predicate in the writer loop tests only stopping. notify_all() raised for a
new job or a new handoff therefore does not satisfy the predicate, and the writer can sleep through
the notification for the full wake timeout.

That statement of the mechanism stands. What was wrong is what it was said to cost.

## The consequence description that was WRONG

~~"a queued write is picked up up to 1 second late" and "no work is even in progress"~~

WRONG, because it omitted the idle gate. Struck through here and kept, not deleted, so that a
future reader can see which framing was in circulation.

Two specific errors:

1. "picked up up to 1 s late" is not the cost. A job queued by save() is deliberately not written
   for about 30 s by design, so the 1 s wake timeout is noise against a 30 s design delay.
2. "no work is even in progress" is misleading. The writer is correctly waiting out the idle gate;
   that is the designed behaviour, not an absence of work.

## The corrected consequence

Bounded latency of up to about 1 s during which INFERENCE DISPATCH IS STALLED - incoming inference
tasks are parked in queue_tasks_deferred - while the writer thread sleeps and no cache work
progresses. It is NOT a hang.

The path that matters is the handoff, not the ordinary queued write:

- queue_handoff() raises the claim synchronously, before the writer can possibly act.
- server_queue::defer_if_handoff() defers EVERY incoming inference task while
  handoffs_in_flight() > 0.
- The claim is only cleared inside run_handoff(), which runs on the writer thread.

So from the moment the sweep queues a handoff, inference dispatch is blocked, and the handoff that
would unblock it cannot start for up to the full 1 s wake timeout.

## Observed evidence (supplied verbatim by the tracing engineer)

  "There is an idle gate the inventory did not mention:
       const int64_t t_gate = jobs_pending.front().t_gate != 0 ? ... ;
       if (params.idle_seconds > 0 && ggml_time_us() - t_gate < int64_t(params.idle_seconds)*1000000) {
           continue;
       }
   idle_seconds defaults to 30 (server-cache-disk.h:33, common/common.h:701). A job queued by
   save() is deliberately not written for ~30 s. So 'a queued write is picked up up to 1 s late' is
   not the cost - the 1 s is noise against a 30 s design delay, and 'no work is even in progress'
   is misleading, since the writer is correctly waiting out the gate.

   The path that matters is the handoff. queue_handoff() raises the claim synchronously:
       handoffs.push_back(std::move(fn));
       n_handoffs_in_flight.fetch_add(1);
       cv.notify_all();
   server_queue::defer_if_handoff() (server-queue.cpp:91-107) defers EVERY incoming inference task
   while handoffs_in_flight() > 0, and the claim is only cleared inside run_handoff() at :2035 -
   which runs on the writer thread. So from the moment the sweep queues a handoff, inference
   dispatch is blocked, and the handoff that would unblock it cannot start for up to the full 1 s.

   Framing the code supports: bounded latency of up to ~1 s during which INFERENCE DISPATCH IS
   STALLED (tasks parked in queue_tasks_deferred) while the writer thread sleeps and no cache work
   progresses. Not a hang."

## Trap for anyone writing a test for this (supplied verbatim)

  "handoffs_in_flight() cannot serve as the signal. queue_handoff() raises the claim synchronously
   before the writer can possibly act... So handoffs_in_flight() reads 1 the instant queue_handoff()
   returns, on both old and new code. It cannot distinguish 'queued' from 'the writer entered the
   body.' A test keyed on it would pass against the old code."

Recorded because it is a false-confidence trap, not because it is a defect. A test keyed on
handoffs_in_flight() would be green against the broken code and would prove nothing.

ANNOTATION 2026-12-28 - the trap was avoided. The test that landed, kv_handoff_pickup_latency, signals
on a timestamp stored by the FIRST STATEMENT of the handoff body on the writer thread, not on the
claim counter. The test reviewer independently confirmed the claim counter is non-discriminating.

## Verification gap (supplied verbatim)

  "The suite therefore does not cover this fix... nothing measures handoff wake delay, the tightest
   relevant bounds are 5000 ms against a 1000 ms delay."

Stated plainly: a green suite here proves NO REGRESSION. It does not prove the fix works. Nothing in
the suite measures handoff wake delay, and the tightest existing bound (5000 ms) is five times the
effect size (1000 ms), so it cannot distinguish the two states.

This follows the standing project convention already recorded in this directory: a documented gap
beats a green test that proves nothing. See
2026-12-28-restore-serialization-test-cannot-prove-fix.md for the same decision applied to a
different area, and 2026-12-28-no-expected-red-marker-mechanism-in-test-registration.md for why
green/red state has to be carried in prose here.

ANNOTATION 2026-12-28 - THIS GAP IS NOW CLOSED, and the text above is kept deliberately. A test named
kv_handoff_pickup_latency measures handoff wake delay directly: five standalone runs at 15-20 us
against a 200,000 us bound. The gap was real when it was written, and the record of it is useful,
because it is the reason the outcome had to be MEASURED rather than inferred from a green suite. The
quote above is a verbatim record of what was true at the time; it no longer describes the current
suite. See "Outcome 2026-12-28" below.

## Disposition - ~~IN FLIGHT / UNKNOWN~~ ANSWERED 2026-12-28

As of 2026-12-28 (original wording, preserved struck through; this was accurate when written):

- ~~The mechanism finding above is confirmed by reading code, as reported by the tracing engineer.~~
  Still true. Unchanged by the outcome.
- ~~A fix for D4 was IN FLIGHT at the time of writing. It had been implemented, built and reported
  green with no regressions, and an independent review was running.~~ Superseded 2026-12-28: the fix
  is implemented and built, and TWO independent reviews have now returned, both PASS. See
  "Outcome 2026-12-28" below.
- ~~The review verdict is UNKNOWN to the recorder. It was not supplied, and the recorder did not
  query it.~~ Superseded 2026-12-28: the verdict has arrived and is recorded below. It was not known
  at the time this section was written, and that was correct then.
- ~~Therefore this record does NOT state that D4 is fixed, approved, merged, rejected, verified or
  closed. Anyone reading this record later must not infer an outcome from it. The outcome has to be
  obtained from whoever owned the review, and this record should be updated then, with a strike
  through the IN FLIGHT wording rather than a silent replacement.~~ Superseded 2026-12-28 by the
  arrival of the outcome. The instruction inside it was followed: the IN FLIGHT wording above is
  struck through, not deleted. This record now DOES state that D4 is fixed in the working tree, and
  ~~states plainly that it is NOT committed, NOT pushed and NOT deployed.~~ ANNOTATED 2026-12-28: the first two are superseded, the last still stands. See "Annotation 2026-12-28" at the end of this file.

~~## Outcome 2026-12-28 - D4 is FIXED IN THE WORKING TREE~~ ANNOTATED 2026-12-28: it is fixed AND committed. See "Annotation 2026-12-28" at the end of this file.

All of this section is SUPPLIED by the agents who traced, built, ran and reviewed the code. The
recorder did not build, run, review or open any of it, and did not open the source or test files
involved. Reported as supplied and attributed.

### The fix

One hunk in the writer loop of server_prompt_cache_disk. The condition-variable wake predicate
changed from testing only `stopping` to also testing for a queued handoff:

    cv.wait_for(lk, std::chrono::seconds(1), [this] {
        return stopping.load() || (!handoff_cancel && !handoff_busy && !handoffs.empty());
    });

The 1-second timeout is UNCHANGED. This closes the mechanism described above: a queued handoff now
satisfies the predicate, so notify_all() can actually wake the writer instead of the writer sleeping
out the full deadline.

### Measured evidence - this is what closes the verification gap

New test: kv_handoff_pickup_latency, in tests/test-server-component.cpp. It measures how long after
queue_handoff() returns before the writer ENTERS the handoff body. The signal is a timestamp stored by
the FIRST STATEMENT of the handoff body, on the writer thread - NOT the claim counter, which reads 1
the instant queue_handoff() returns on both old and new code. That is exactly the false-confidence
trap recorded earlier in this file, and the test avoids it.

FIVE STANDALONE RUNS, stderr verbatim:

    [kv_handoff_pickup_latency] entered = 1, latency = 17 us, bound = 200000 us
    [kv_handoff_pickup_latency] entered = 1, latency = 15 us, bound = 200000 us
    [kv_handoff_pickup_latency] entered = 1, latency = 18 us, bound = 200000 us
    [kv_handoff_pickup_latency] entered = 1, latency = 19 us, bound = 200000 us
    [kv_handoff_pickup_latency] entered = 1, latency = 20 us, bound = 200000 us

Spread min 15 us, max 20 us. Roughly 10,000x under the 900,000 us window-expiry signature and 13,000x
under the 200,000 us bound. entered = 1 in all five runs.

Inside the full suite: 65 us. Still about 3000x under the bound.

Full suite after the change: 152 tests, 1206 assertions, 0 failures, 0 exceptions, exit 0.
Previously 151/1205/0. The +1 test and +1 assertion match exactly one added test.

The eight previously-green KV and lock tests all still pass individually.

### Independent review of the fix: PASS

No confirmed defects, no potential risks, no architectural concerns. On the point that mattered most -
busy loops are prohibited and would not show up as a test failure, only as CPU burn in production:

  "Spin-freedom survives scrutiny. wait_for reacquires lk before returning, and the same lock remains
   held through the branch... All branch-relevant handoff state is protected by that mutex. A true
   handoff clause therefore pops one element and sets handoff_busy; other writers, including the
   up-to-eight writers created at lines 443-445, cannot simultaneously take another. Cancel and
   shutdown wakes do not create a spin."

(Line numbers in that quotation are the reviewer's, point-in-time, and unreliable - same caveat as at
the top of this file.)

### Independent review of the new test: PASS

Safe to commit as-is. Confirmed the measured number is what the author says it is, and that there is
NO confound between popping the handoff and calling the callback:

  "No refresh, file I/O, sleep, or additional wait occurs between popping the handoff and fn(). No
   permit acquisition because make_disk_params() leaves kv_cpus empty and kv_threads at zero, so
   permits remains null."

It also confirmed that the test CANNOT pass against the old predicate during normal execution, and
that the claim counter is indeed non-discriminating.

### Two facts a future reader would otherwise have to rediscover

1. The broader predicate variant was CONSIDERED AND REJECTED, and the reviewer independently
   CONFIRMED that rejection. A job-queue clause would immediately retry when the idle gate rejects a
   job, and would retry after permit starvation because remaining jobs are spliced back to the front.
   The reviewer: "The 1-second deadline remains necessary pacing for those paths." So the 1 s timeout
   staying in place is a decision, not an oversight. Do not "clean it up".

2. WORDING CORRECTION from the reviewer, because the original author's phrasing was too absolute:
   "Every wake does work" is NOT universally true. `stopping` can make the predicate true with an
   empty handoff queue, or while another writer holds handoff_busy. Those are shutdown paths, not
   busy loops. The queue-length bound applies to HANDOFF-CAUSED wakes only. Recorded here so the
   absolute form of the claim does not get repeated as fact.

## Limits on this record - do not overstate any of these

(a) DISCRIMINATION AGAINST THE OLD PREDICATE IS REASONING PLUS THE MEASURED NUMBER, NOT A
    REVERT-AND-RERUN. Nobody reverted the fix to observe the old behaviour. The measured 15-20 us is
    strong evidence - the old code's only exit is the ~1000 ms deadline - but it was NOT observed by
    reverting, and this record must not be read as claiming it was.

(b) THE TEST MEASURES WRITER ENTRY INTO THE HANDOFF BODY. It does NOT measure the dispatch stall that
    the delay caused. server_queue::defer_if_handoff() is a different unit, covered by a different
    test. Do not claim the stall was measured. The corrected consequence earlier in this file is
    still a code-reading conclusion on that point.

(c) THE TEST'S FLAKE RISK IS LOW BUT NOT ZERO. A false failure would need the writer thread to be
    unscheduled for over 200 ms. Five runs showed a 5 us spread, which is consistent with a
    condition-variable wakeup rather than a timeout path - but five runs is five runs.

~~(d) NOTHING HAS BEEN COMMITTED OR PUSHED. The change is in the working tree, UNCOMMITTED.~~ ANNOTATED 2026-12-28: FALSE. See "Annotation 2026-12-28" at the end of this file. It is not
    ~~merged, not pushed, not released and not deployed.~~ ANNOTATED 2026-12-28: the first two are superseded, the last two still stand. It is none of those things.

(e) IT IS NOT DEPLOYED. The owner deploys manually, and his container's build configuration is
    UNKNOWN to every agent involved. Nothing in this record implies production behaviour has changed.

## Confidence

- The corrected consequence: CONFIRMED by reading code, as supplied by the tracing engineer.
  ~~NOT built, NOT run, NOT measured, NOT observed at runtime. NO test covers it. Do not upgrade this
  to execution-verified.~~ Partly superseded 2026-12-28: the handoff wake delay is now measured
  (15-20 us standalone, 65 us in-suite). What is STILL true and must not be upgraded: the DISPATCH
  STALL itself was not measured. See limit (b) below.
- The handoffs_in_flight() trap: CONFIRMED by reading code on the same basis, and independently
  re-confirmed by the test reviewer in the 2026-12-28 review.
- The verification gap: CONFIRMED as a statement about suite coverage on the same basis. CLOSED
  2026-12-28 by kv_handoff_pickup_latency. Kept, not removed.
- ~~The disposition of D4: UNKNOWN. Plainly unknown, not pending, not expected.~~ Superseded
  2026-12-28: the disposition has arrived. D4 is FIXED IN THE WORKING TREE, reviewed twice, both
  PASS, with measured evidence. ~~Not committed and not deployed.~~ ANNOTATED 2026-12-28: it IS committed and pushed; still NOT deployed. See "Annotation 2026-12-28" at the end of this file.

## Likely impact

- If the corrected framing is not recorded, the defect keeps being described as "a write is up to
  1 s late", which understates it by an order of magnitude and points at the wrong subsystem. The
  real exposure is that inference dispatch is parked for up to about 1 s on every sweep that raises
  a handoff, while the writer sleeps and no cache work happens.
- A reader who takes the old framing will not look at defer_if_handoff() at all, because "a write is
  late" reads as a cache-side nuisance rather than a serving-path stall.
- A future test author who does not see the handoffs_in_flight() note may write a test that passes
  against the broken code and record it as coverage.
- Impact of the gap: anyone treating a green suite as proof that the fix works will be wrong.

## Why this is recorded rather than closed

The recording segment's authorization was to correct the description, not to adjudicate the defect.
The fix lane and the independent review are separate authorized work owned elsewhere. This record
carries the corrected consequence and the verification gap so they survive in the public checkout,
and ~~it deliberately leaves the outcome open~~ it left the outcome open. Superseded 2026-12-28: the
outcome has since arrived and is recorded in "Outcome 2026-12-28" above. The original recording
segment still adjudicated nothing; it recorded a description and a gap, and this update records the
outcome that was supplied to it.

## Why this is a separate record

Recorder's dedup note (2026-12-28, recording segment). Searched tech-debt/ for an existing record
covering D4, notify_all, cv predicate, writer wake, idle gate, idle_seconds, handoffs_in_flight,
defer_if_handoff or the D1-D9 defect list. The only record mentioning "handoff" is
2026-12-28-no-expected-red-marker-mechanism-in-test-registration.md, and it mentions a handoff only
as the name of an unrelated existing test, kv_lock_handoff_preserves_cross_process_exclusion. No
existing record covers this predicate defect, its consequence, the idle gate, or the wake-delay
verification gap, so nothing was appended to an existing file.

## Annotation 2026-12-28 - D4 is committed and pushed; still NOT deployed

- Date: 2026-12-28
- Status: CORRECTED on repository state. Every "NOT committed" and "NOT pushed" statement in this file is superseded. The "NOT deployed" statements are UNAFFECTED and still stand.
- Originating task: the same correction segment; this is RECORD 3 of that set.
- Method: read-only git. `git log`, `git show --stat`, `git merge-base --is-ancestor` and `git status` only. No commit, push, merge, reset, rebase, checkout or stash, and no other write. No network request was made; every fact below comes from the local object database and the remote-tracking refs already present locally.
- Confidence: CONFIRMED, verified directly against the local repository.

### Verified repository state

~~HEAD == origin/master == c029cf0d11a595c280a3f62afd1f07e6b1407574.~~ ANNOTATED 2026-12-28: true at that observation only, not a standing fact. HEAD has since moved to 180d9fc74f3c1aa1050ef9122f0bdcf6f7508f85, the tests commit. origin/master was still c029cf0d11a595c280a3f62afd1f07e6b1407574 at the time of this annotation, so HEAD and origin/master are no longer equal and that newer commit is NOT pushed. The "PUSHED yes" statement further down this section covers the D4 commit named below it and does not extend to the newer one. The working tree was clean (`git status --porcelain` empty) when read.

The D4 change is carried by commit 7564c1757ac3c13714b48e82cf06418f9c8a2edc, "server : wake the writer on a queued handoff", Mon Dec 28 09:26:20 2026 -0500. Its diffstat is 2 files changed, 106 insertions(+), 1 deletion(-), namely tools/server/server-cache-disk.cpp (8 lines) and tests/test-server-component.cpp (99 lines).

`git merge-base --is-ancestor` returns success for 7564c1757ac3c13714b48e82cf06418f9c8a2edc against HEAD, so it is in the current history and reachable from origin/master.

Also verified as an ancestor of HEAD, for the separate purpose of RECORD 2: b227e1587b7b9354d6a8d9551b6efdc146b6344f, "server : identify prompt cache files by physical instance". That commit is NOT claimed here as part of D4.

No audit was made for additional commits that might carry further parts of D4. Only the one named above was identified.

So: COMMITTED yes. PUSHED yes, in the sense that origin/master contains the commit in the local remote-tracking ref. The statement "(d) NOTHING HAS BEEN COMMITTED OR PUSHED" and the other struck statements above were true when written and are now false.

### What is explicitly NOT claimed

- NOT DEPLOYED. Nothing here says the change is live. The owner deploys manually.
- The build configuration of the owner's container is UNKNOWN and was not inspected. This annotation makes no statement about it.
- NO production behaviour change is implied. This annotation records repository state only. Committed and pushed is not released, and released is not deployed.
- No test was run in this segment. The PASS results quoted elsewhere in this file are carried over from the original recording and were not re-verified here.

### Why this is outside scope

A repository-state correction is documentation. No git write was performed, no build was run, no test was run, and no product file was edited. Whether to deploy is the owner's call and is not proposed here.
