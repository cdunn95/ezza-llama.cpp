# test_cache_disk_stale_serial_tmp_cleaned probably passes on timing rather than on behaviour

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Incidental, surfaced while assessing a completed full build and test run. A precise task identifier was not supplied to the recorder.
- Affected path / symbol: tools/server/tests/unit/test_cache_disk.py, test test_cache_disk_stale_serial_tmp_cleaned, around line 510. LINE NUMBER IS POINT-IN-TIME AND UNRELIABLE; the recorder did not open the file in this segment.
- Confidence: SPLIT, and deliberately so.
  - CONFIRMED BY READING: the mechanism below. Both the ten-second poll window against a sixty-second timer, and the unverified planted pid.
  - SUSPECTED: the FLAKINESS itself. It has NOT been observed. The test requires a live server and a model download and was not run, so nobody has watched it pass or fail on timing. Do not upgrade this to observed.
- Observed evidence: Transcribed as supplied. The recorder did not open the test file and ran nothing.
  - The test plants a tmp file named ...cache.999999.0.tmp, ages it 30 seconds via os.utime, processes one prompt, then polls for TEN seconds (range(200) x sleep(0.05)). Its comment says "cleaned by the next refresh".
  - But since the temp-file-ownership change, refresh() NO LONGER REMOVES tmps - it only skips them. The sole reclamation path is now sweep_orphan_tmps(), which fires AT MOST ONCE PER 60 SECONDS per cache object, on a single shared atomic rather than per writer thread.
  - A ten-second window cannot reliably catch a sixty-second timer. Whether the test passes depends on how long the server had been up.
  - Separately, the test plants pid 999999 without verifying that pid is dead. pid_alive() returns true for any pid that kill(pid, 0) accepts, so on a host with pid_max above 999999 - the default on many distros - that pid may belong to a live process, in which case the file is correctly kept and the test fails for a SECOND reason.
- Likely impact: A test that passes or fails on timing rather than on behaviour. It provides no reliable coverage of orphan reclamation. The second mechanism compounds it: a failure there would be a false alarm about correct product behaviour, not about a defect.
- Why outside scope: The test's disposition is a question reserved for the owner - whether to delete it with a recorded reason and migrate the intent to the C++ suite, leave it failing as a visible marker, or weaken it. Weakening it would be refused; the standing project rule is that assertions are never relaxed or restructured to force a result. This record exists so that decision has evidence behind it.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Where a deterministic replacement belongs, per the test owner

Recorded as supplied, because it bounds any future fix and stops one being attempted in the wrong harness.

The test owner has separately established that a DETERMINISTIC replacement belongs in tests/test-server-component.cpp, NOT in the Python harness. The reason is structural: in Python the cache object lives as long as the server, so its first sweep has already fired before any test runs, and no test can observe that first sweep.

The deterministic ordering, stated by the owner: PLANT BEFORE CONSTRUCT. This works because t_tmp_sweep is initialised to 0 and the guard short-circuits on it, so constructing the cache object after the tmp file exists lets the first sweep see and reclaim it deterministically.

This is a direction recorded for the owner's decision. It is not a recommendation from this record and it authorises no change.

## Two things this record does NOT claim

- It does NOT claim the test currently fails. It has not been run.
- It does NOT claim sweep_orphan_tmps() is defective. The sixty-second cadence and the shared atomic are the designed behaviour; the finding is that a test built around them cannot be reliable.

Recorder's dedup note (2026-12-28, recording segment): checked this directory by component and by symptom before creating this file. Searches covered test_cache_disk_stale_serial_tmp_cleaned, stale_serial_tmp, sweep_orphan_tmps, t_tmp_sweep, os.utime, pid 999999, plant before construct, sixty seconds, and test_cache_disk.py. No existing record names that test, that symbol or that harness behaviour. A new file was created rather than an append.

Nearest neighbours, all read and all rejected as duplicates:
  - 2026-12-28-p5-shadows-queue-overflow-eviction-in-cap-tight-configs.md - the nearest in harness, a DIFFERENT test in the SAME Python file (test_cache_disk_queue_eviction_still_savable). Its subject is a test that silently stopped exercising its stated path because of a budget claim reordering. Different test, different mechanism, and it is not about timing or sweep cadence.
  - 2026-12-28-t-load-metric-change-unobserved.md - also concerns this Python file, but as a COVERAGE GAP (no test reads load_seconds_total), not as a test that passes for the wrong reason.
  - 2026-12-28-pid-alive-resolves-pids-in-local-namespace-only.md - shares the pid_alive() subject, but is about a PRODUCTION exposure where a live writer's tmp could be reclaimed across pid namespaces. This record's pid point is about a TEST planting an unverified pid, which is the opposite failure direction.
  - 2026-12-27-pid-alive-fails-open-non-linux.md - about pid_alive_with_starttime returning true unconditionally on non-Linux in two other files. Different function, different platforms, different consequence.
  - 2026-12-28-tmp-files-failing-strict-grammar-never-removed.md and 2026-12-28-tmp-max-age-under-charges-live-slow-writer.md - both concern tmp reclamation in the PRODUCT, not in the test.
  - 2026-12-28-flush-returns-before-the-slice-is-freed.md - warns test authors off a racy assertion, but about memory release after flush(), not about tmp sweep cadence.

No fix, remedy or test change is proposed, implied or admissible from this record. The disposition is the owner's.

## CORRECTION 2026-12-28 - the shared atomic in sweep_orphan_tmps() is NOT a functioning gate

Appended by a recordkeeping session on 2026-12-28. Append-only: nothing above this line was deleted, rewritten, reordered or paraphrased. This is a correction to a claim in the BODY of this record, not to its title, its status line or its disposition.

WHERE THIS SECTION AND THE TEXT ABOVE DISAGREE, THIS SECTION IS CURRENT.

### The specific claim that is REFUTED

Line 32 above states, in one sentence:

    The sixty-second cadence and the shared atomic are the designed behaviour

THE HALF OF THAT SENTENCE CONCERNING THE SHARED ATOMIC IS REFUTED. The shared atomic in `sweep_orphan_tmps()` is NOT a functioning gate, so it is not "the designed behaviour" in the sense of working as designed. Its check-and-set is a PLAIN LOAD (line 1669) FOLLOWED BY A PLAIN STORE (line 1677), NOT a compare-and-swap. It therefore DOES NOT ADMIT ONE SCAN AT A TIME: up to 8 writer threads can each observe the deadline as due before any of them writes the new value, and all N then perform serialized scans.

### The claims in this record that are UNAFFECTED

Stated precisely, because this record is NOT wrong overall and must not be read as retracted:

- THE SIXTY-SECOND CADENCE IS UNAFFECTED. Nothing in this correction disputes the cadence, and nothing here calls it a defect.
- THE CENTRAL FINDING OF THIS RECORD IS UNAFFECTED: that a test built around the sweep cannot be reliable. The correction STRENGTHENS that finding rather than weakening it, because the gate such a test would depend on does not admit one scan.
- Line 31 above - that this record does NOT claim the test currently fails - stands.
- The title, the status line, the "Two things this record does NOT claim" section heading, and the record's scope disclaimers all stand.

### Consequence for a reader

SOMEONE LANDING IN THIS RECORD FIRST WAS TOLD THE SHARED ATOMIC IS FINE. IT IS NOT. Do not rely on anything line 32 says about the shared atomic without reading this correction. Line 32 remains in place above, verbatim, as the record of what was believed when it was written.

### Where the detail lives

`2026-12-28-orphan-tmp-sweep-gate-is-not-a-gate.md` OWNS THE DETAIL: the mechanism, the thread count and its sizing, why the outcome is redundant work rather than corruption, and the specified-but-unimplemented `t_tmp_attempt` design that would close the defect. That record's content is deliberately NOT duplicated here. It was NOT edited to carry this correction.

### Confidence

CONFIRMED BY AN INDEPENDENT SENIOR CODE TRACE, AS RECORDED IN THAT RECORD. This is NOT independently verified by the recorder of this correction, who read none of the product source, ran no analysis on it, and took the finding as relayed.

### Instance of a known failure mode

This correction IS AN INSTANCE OF THE DEPENDANT-SWEEP FAILURE MODE, cross-referenced rather than restated in `2026-12-28-no-dependant-sweep-mechanism-for-corrected-premises.md`. It is folded into that record's pattern rather than filed as a separate record, deliberately.

Recorder's additivity note (2026-12-28): this record is UNTRACKED in git, so `git diff` cannot be used to isolate the append. The authoritative test is a byte-prefix comparison against a pre-edit copy of the working tree: the original bytes are a strict prefix of the file after the append. Line numbers cited above are point-in-time and refer to this record, not to any product file.
