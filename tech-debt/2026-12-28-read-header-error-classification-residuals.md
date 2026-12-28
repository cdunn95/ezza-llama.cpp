# two residual error-classification edges in the cache-disk read and refresh paths

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: tools/server/server-cache-disk.cpp, symbols read_header(), refresh(), read().
- Scope note: This record covers TWO distinct observations from the implementing engineer's incidental findings. They are kept separate below and are not merged into one claim.

## Observation A - a file that vanishes mid-scan is classified malformed and removed

- Observed evidence (verbatim): "A file that vanishes between directory_iterator and ifstream open is now classified malformed_error and fs::remove is called on the path. Pre-existing behaviour (it was std::runtime_error and removed the same way); the unlink is a no-op unless a replacement appeared at that exact name in the window. Same lane as (2)."
- Context: A concurrent correction introduced a new server_cache_disk_malformed_error type and made refresh() removal gated on an explicit verdict type. This observation says the VANISHED-file case still lands in that removal path. The engineer classified it as pre-existing and unchanged in behaviour - the exception TYPE changed, the removal behaviour did not.
- Confidence: CONFIRMED as pre-existing and behaviour-unchanged, per the engineer. The window itself is narrow and was not reproduced.
- Likely impact: A file that disappears between the directory scan and the open is treated as malformed and an unlink is attempted on its path. The unlink is a no-op unless a different file appeared at that exact name inside the window, in which case the replacement is destroyed. Bounded and narrow.
- Why outside scope: Pre-existing, behaviour-unchanged by the authorized patches, and closing it would require taking the directory lock on the read path, which was explicitly prohibited because it activates a budget double-hold at io_threads = 1.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Observation B - one throw site was deliberately left unconverted

- Observed evidence (verbatim): read() throws bare std::runtime_error("invalid checkpoint size") - I deliberately did not convert it to malformed_error. read() unlinks nothing, so the classification has no removal consequence, and converting it would be scope drift. Noted for consistency only.
- Confidence: CONFIRMED as a deliberate decision by the engineer, not an oversight.
- Likely impact: None functionally. It is a consistency gap in error typing only, with no removal consequence because read() unlinks nothing. Recorded so a future reader does not mistake it for an omission during a later cleanup.
- Why outside scope: Explicitly identified by its author as having no functional consequence, and converting it was judged scope drift.
