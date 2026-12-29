# bare git push in this checkout targets ggml-org/llama.cpp, not the fork

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: repository configuration - branch.master.remote, branch.master.pushRemote, push.default - in /home/cdunn/projects/llama.cpp.
- Confidence: CONFIRMED by direct configuration reads. The 403 outcome is a HYPOTHESIS, not verified - no network call was made.
- Observed evidence: Transcribed verbatim from the read-only investigation (configuration reads, then the lane's statements):
  branch.master.remote = upstream
  branch.master.merge = refs/heads/master
  branch.master.pushRemote = unset
  git rev-parse --abbrev-ref master@{upstream} -> upstream/master
  git rev-parse --abbrev-ref master@{push} -> upstream/master
  git status itself says: Your branch is ahead of 'upstream/master' by 42 commits. (use "git push" to publish your local commits)
  push.default is unset at local, global, and system scope (all three empty; remote.pushDefault also unset). Therefore it defaults to simple.
  Lane's conclusion: CONCLUSION: a bare git push on this checkout targets ggml-org/llama.cpp, not the fork. Git is actively advertising that command as the way to publish. Anyone - including a future session resuming this repo - typing git push here aims at public upstream with 42 commits.
  Severity qualification: In practice GitHub should reject it with a 403, since Cdunn95 has no write access to ggml-org/llama.cpp; but we must not rely on that, and the command must never be attempted.
  Remote inventory:
  mxxm     https://github.com/mxxm-t/mx-llama.cpp.git
  origin   https://github.com/cdunn95/ezza-llama.cpp
  upstream https://github.com/ggml-org/llama.cpp
  Note: Three remotes exist, two of which are not the target (upstream = public ggml-org, mxxm = a third-party fork). Any command using a bare git push or a wrong remote name is a misdirect. mxxm in particular should never be a push target from this checkout.
- Likely impact: A bare git push aims 42 commits at a public repository the user does not control. The expected outcome is a permission rejection, so the likely harm is limited; but the command must never be relied upon or attempted, and a future session or contributor reading only git status would be directed straight into it.
- Why outside scope: Changing branch tracking or push.default is a repository configuration change the owner has not authorized. The pending push avoids the hazard by naming an explicit remote and a fully-qualified refspec rather than by altering configuration. Recorded because it is a live trap for any future work in this checkout.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Safe form to use: git push origin refs/heads/master:refs/heads/master
Note: an explicit remote overrides branch.master.remote, there is no remote.origin.push refspec, no remote.origin.mirror and no remote.pushDefault that could broaden it, and a fully-qualified destination removes all push.default inference.

## ADDENDUM 2026-12-28 - provenance of the mxxm remote is unknown

Appended by a recordkeeping session on 2026-12-28. No git write operation was performed; git configuration was not modified. Nothing above was deleted or reworded.

- The remote inventory above already lists mxxm. What is NOT recorded anywhere in this directory is WHY it is configured. Nothing in the repository establishes the provenance of the mxxm remote.
- Supplied as https://github.com/mxxm-t/mx-llama.cpp. Note a transcription difference: the inventory above lists the same remote with a trailing .git. The recorder did not re-read the configuration to settle which is exact.
- The hazard described above is unchanged and is NOT what this addendum adds. The bare-push hazard is already recorded here. This addendum records only the open question of provenance.
- Confidence: CONFIRMED that the remote is present. Provenance UNKNOWN, not suspected of anything specific.
- Likely impact: an unfamiliar remote adds to the confusion about where pushes go in this checkout, on top of the misdirection already recorded above.
- Why recorded rather than filed separately: the subject is this checkout's remote configuration, which this record owns. Modifying git configuration is explicitly forbidden, so no action was taken on it.

## CORRECTION 2026-12-28 - the bare-push hazard described above is RESOLVED

Appended by a recordkeeping session on 2026-12-28. Append-only: nothing above this line was deleted, rewritten or paraphrased, including the title, the body and the 42-commit figure. No git write operation was performed; git configuration was not modified. All observations below are read-only (`git --no-optional-locks`).

WHERE THIS SECTION AND THE TEXT ABOVE DISAGREE, THIS SECTION IS CURRENT.

### What is now stale

1. THE TITLE AND BODY ASSERT THAT A BARE `git push` IN THIS CHECKOUT TARGETS `ggml-org/llama.cpp`. THAT IS NO LONGER TRUE. The remote it would have targeted is gone.
2. THE 42-COMMIT FIGURE IS STALE ON TWO SEPARATE COUNTS, and both must be recorded because they are different failures:
   - THE FIGURE WAS ALREADY WRONG WHEN IT WAS READ. A subsequent `branch -vv` showed `ahead 54`, not 42. So the number was inaccurate at the moment it was transcribed.
   - THE HAZARD THE FIGURE DESCRIBED IS NOW GONE REGARDLESS OF ITS ACCURACY.
   Neither figure is re-derivable now, because the upstream tracking config they were counted against no longer exists. Current observed state: master is 0 commits ahead of `origin/master`.
3. `branch.master.remote = upstream` AND `branch.master.pushRemote = unset` ARE NO LONGER THE CONFIGURATION. Both tracking keys are now DELETED, not merely unset. `git remote remove upstream` in Git 2.43 removes `branch.master.remote` and `branch.master.merge` WHOLESALE rather than orphaning them.

### What is now true, confirmed by direct read-only observation

- `git remote` lists `mxxm` and `origin` ONLY. `upstream` is ABSENT.
- `git rev-parse --abbrev-ref master@{upstream}` -> `fatal: no upstream configured for branch 'master'`, exit 128.
- `git rev-parse --abbrev-ref master@{push}` -> `fatal: no upstream configured for branch 'master'`, exit 128.
- `git push --dry-run` on master exits 128 with `fatal: The current branch master has no upstream branch`, ABORTING LOCALLY BEFORE ANY NETWORK ACCESS. A bare push can no longer reach ggml-org even in principle, because it never gets as far as a network connection.
- GIT'S OWN CORRECTIVE HINT NOW READS `git push --set-upstream origin master`, WHICH POINTS AT THE FORK. Previously git advertised the ggml-org command as the way to publish; IT NO LONGER DOES. This reverses the specific harm the record above describes, since that record's severity rested on git actively advertising the dangerous command.
- `push.default` and `remote.pushDefault` remain UNSET, as recorded above.
- `branch.master.remote` and `branch.master.merge` are ABSENT from configuration.
- 1221 `refs/remotes/upstream/*` refs were deleted. `origin` (2 refs) and `mxxm` (15 refs) are UNTOUCHED.

THE HAZARD IS RESOLVED. Stated plainly, because the title of this record still says otherwise and a reader who lands on the title first would be misinformed: a bare `git push` in this checkout no longer targets `ggml-org/llama.cpp`. It fails locally.

### What remains correct and must NOT be corrected away

- THE SAFE-PUSH GUIDANCE `git push origin refs/heads/master:refs/heads/master` IS STILL CORRECT, and is now ALSO THE ONLY SENSIBLE FORM. It names an explicit remote and a fully-qualified refspec, so it never depended on the tracking config that was deleted. The reasoning recorded in the "Safe form to use" lines above is untouched and still holds.
- THE `mxxm` PROVENANCE ADDENDUM IS UNAFFECTED BY THIS CHANGE AND STANDS. It records an open question about why the mxxm remote is configured. `mxxm` is still present with 15 refs, so the question is still open and unchanged.

### Cross-reference

`2026-12-28-upstream-remote-removed-deletes-branch-tracking-config.md` OWNS THE POST-REMOVAL STATE: the deleted tracking keys, the ref counts, the Git 2.43 deletion semantics, the timing discrepancy between "about to be made" and observed-complete, and the `scripts/pr2wt.sh:33` consequence that the removal did NOT fix. Its content is deliberately NOT duplicated here. This section corrects the assertions in THIS record that the removal invalidated; that record describes the change itself.

### Not to be done on the strength of this correction

- Do not treat the bare-push or bare-pull hazards as still live.
- Do not "restore" `branch.master.remote` or the `upstream` remote. Their absence is what closes both hazards.
- Do not restate the 42-commit figure as current. It was already wrong, and it describes a hazard that no longer exists.
- Do not read this record's title as accurate. It is preserved verbatim above for history and is corrected here.
- Do not read the mxxm provenance question as closed.

Recorder's additivity note (2026-12-28): this record is TRACKED in git but already carried an uncommitted prior-segment modification, so `git diff` cannot isolate this append. The authoritative test used was a byte-prefix comparison against a pre-edit copy of the working tree: the original bytes are a strict prefix of the file after the append.
