# The upstream git remote was removed, and the removal deleted branch.master tracking config as a side effect

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch (the REMOVAL IS DONE; what remains unfixed is the pr2wt.sh consequence below)
- Originating task: UNKNOWN - no task identifier was supplied to the recorder. The facts come from a prior read-only investigation, relayed by the dispatcher. The recorder performed no git write and changed no configuration.
- Affected path / symbol: repository configuration in /home/cdunn/projects/llama.cpp - the `upstream` remote, `branch.master.remote`, `branch.master.merge`. Secondarily scripts/pr2wt.sh:33, which reads `remote.upstream.url`.
- Confidence: MIXED, and split explicitly below. The CURRENT STATE is CONFIRMED BY DIRECT READ-ONLY OBSERVATION by the recorder. The Git 2.43 deletion semantics and the 1221-ref figure are AS SUPPLIED and were NOT independently re-derived.
- Observed evidence: Transcribed as supplied, then confirmed where the recorder could confirm it without a git write.

## What was removed, and what took with it

Before the removal:

    branch.master.remote = upstream
    branch.master.merge  = refs/heads/master

So a bare `git push` on master targeted `ggml-org/llama.cpp`, and a bare `git pull` would have fetched and MERGED upstream into the fork's master. That hazard is already recorded in 2026-12-27-bare-git-push-targets-public-upstream.md and is not restated here as a new finding.

`push.default` and `remote.pushDefault` are both UNSET, so `simple` applies and the destination resolves through `branch.master.remote`.

`git remote remove upstream` in Git 2.43 DELETES `branch.master.remote` and `branch.master.merge` WHOLESALE rather than orphaning them. Verified experimentally in throwaway repos, per the supplying investigation.

THEREFORE THE REMOVAL INCIDENTALLY DEFUSES BOTH HAZARDS. A bare push and a bare pull would each fail with "no upstream branch" instead of reaching ggml-org. Neither hazard needed a separate fix; removing the remote removed the destination.

- Likely impact: POSITIVE for the removal itself. Two misdirection hazards are closed as a side effect. This is recorded because an incidental improvement is still a change to the repository's behaviour and is otherwise invisible in `git diff` and `git log`.

## Current state, CONFIRMED by direct read-only observation

The recorder ran read-only git queries only - `git --no-optional-locks config`, `remote`, `for-each-ref`, `rev-parse`, `config --list`. No git write of any kind.

  - `git remote` lists `mxxm` and `origin` ONLY. `upstream` is ABSENT.
  - `branch.master.remote`, `branch.master.merge` and `branch.master.pushRemote` are ALL UNSET / ABSENT.
  - `git rev-parse --abbrev-ref master@{upstream}` returns: fatal: no upstream configured for branch 'master'
  - `push.default` UNSET, `remote.pushDefault` UNSET - `simple` applies, as supplied.
  - `refs/remotes/origin` = 2 refs, `refs/remotes/mxxm` = 15 refs. BOTH UNTOUCHED, matching the supplied figures exactly.
  - `refs/remotes/upstream` = 0 refs.
  - git version on this host is 2.43.0, matching the version the deletion semantics were stated for.
  - `branch.feat/dupe-persistent-kv.remote = origin` SURVIVES, and `branch.feat/dupe-persistent-kv.merge = refs/heads/master` survives with it. It references a remote that was not removed, so the wholesale deletion did not reach it. This is the useful contrast case: the deletion is scoped to the removed remote's branches, not applied to all branch tracking.

NOT INDEPENDENTLY VERIFIABLE: the figure of 1221 deleted `refs/remotes/upstream/*` refs. Those refs no longer exist, so the count cannot be re-derived after the fact. It is recorded AS SUPPLIED.

## Timing discrepancy, recorded rather than silently corrected

The assignment described this change as one that "is about to be made". DIRECT OBSERVATION SHOWS IT HAS ALREADY EXECUTED: the remote is gone, the tracking keys are gone, and the upstream refs are gone.

Both statements cannot be true of the same moment. The recorder did not investigate why and did not attempt to reconcile them - the removal may have landed between the assignment being written and this record being made. What is recorded here is the OBSERVED state, because a record that describes a completed change as pending would be wrong in the direction that matters: a reader would look for a hazard that no longer exists.

If a further configuration change is genuinely pending, it is a DIFFERENT change and needs its own record.

## CONSEQUENCE NOT FIXED: scripts/pr2wt.sh

`scripts/pr2wt.sh:33` reads `remote.upstream.url`. After the removal, its `||` fallback resolves to `remote.origin.url`, SILENTLY RETARGETING THE GITHUB API QUERY AT THE FORK.

For an upstream-only PR number the query 404s, `meta` comes back empty, and with NO `set -e` the script proceeds into `git remote add pr/$PR ""` and fails confusingly.

THIS WAS DELIBERATELY NOT EDITED. The owner has never used this script and does not use it, and it is UPSTREAM-MAINTAINED. Editing it would create a fork divergence that conflicts on future upstream merges. The cost of the divergence was judged higher than the cost of a broken script nobody runs.

  LINE NUMBER IS POINT-IN-TIME. The recorder confirmed only that scripts/pr2wt.sh EXISTS (90 lines). The recorder did NOT read the script and did not verify line 33 or the `||` fallback. That is the supplying investigation's finding, transcribed.

- Why outside scope: for scripts/pr2wt.sh, fixing it means editing an upstream-maintained file and forking it, which is a deliberate trade the owner already made in the other direction. Reversing that trade is the owner's decision.
  General: This is a record of a configuration change and its side effects. It is not required for any of the user's named deliverables.

## The owner's safe command is unaffected

The owner's explicit instruction was:

    git push origin refs/heads/master:refs/heads/master

THAT COMMAND IS UNAFFECTED BY THE REMOVAL. It names an explicit remote and a fully-qualified refspec, so it does not depend on `branch.master.remote`, on `push.default`, or on any tracking config. It worked before the removal and works after it.

## Relationship to the existing record - and a staleness flag

2026-12-27-bare-git-push-targets-public-upstream.md describes the pre-removal state. Its title asserts that a bare `git push` in this checkout TARGETS ggml-org/llama.cpp, and its Likely impact says a bare push aims 42 commits at a public repository the user does not control.

THOSE ASSERTIONS ARE NOW STALE. The remote and the tracking config they depended on no longer exist, so a bare `git push` now fails with "no upstream branch" rather than targeting ggml-org.

THE EXISTING RECORD WAS NOT EDITED. Appending a correction to it was not authorised in this segment. This is reported to the dispatcher as a decision point, not acted on. Until it is corrected, a reader who lands on that record first will be told about a hazard that has been closed - the same dependant-sweep shape recorded in 2026-12-28-no-dependant-sweep-mechanism-for-corrected-premises.md.

The existing record's ADDENDUM about the mxxm remote provenance is UNAFFECTED and remains open. mxxm is still present with 15 refs.

## Not to be done from this record

- Do not "fix" scripts/pr2wt.sh on the strength of this record. The non-edit was a deliberate owner decision with a stated rationale.
- Do not restore the `upstream` remote or the `branch.master.*` keys. Their absence is what closes both hazards.
- Do not read the defused hazards as still live. The bare-push and bare-pull hazards are closed by the removal.
- Do not treat the 1221-ref figure as recorder-verified. It is supplied and no longer re-derivable.
- Do not read this record as authorising any further git configuration change.

Recorder's dedup note (2026-12-28, recording segment): checked this directory before creating this file. Searches covered `upstream`, `remote`, `push.default`, `pushDefault`, `branch.master`, `pr2wt`, `tracking`, "git remote", `refs/heads/master`, `ggml-org`, `mxxm`, 1221, `set -e` and "no upstream branch".

NO existing record covers the removal. Searches for "remote remove", "removed the upstream", `defus`, "no upstream configured" and "branch tracking config" ALL returned ZERO hits directory-wide. `pr2wt` returns ZERO hits, so the script has no prior record at all. A new file was created rather than an append.

The one overlapping record, read in full and cross-referenced rather than merged:
  - 2026-12-27-bare-git-push-targets-public-upstream.md owns the PRE-removal hazard and the mxxm provenance question. It is not about the removal, its side effects on branch tracking, or pr2wt.sh. Its own text predates the change. It is flagged as stale above, and was NOT edited.

No fix is proposed, implied or admissible from this record beyond the owner's existing decisions.
