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
