# Debt record ordinals have no durable anchor, so every new file silently renumbers the ones after it

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN as a product task - this is a defect in the RECORDING PROCESS itself, surfaced by two recording sessions into tech-debt/ on 2026-12-28 and accepted by the owner for recording. No product requirement is involved.
- Affected path / symbol: the tech-debt/ directory's record-identity convention. There is no single file or symbol at fault; the defect is a property of how records are named and addressed. Files affected by any renumbering: all records in the directory, which stood at 76 as of 2026-12-28 including this one (75 before it was created).
- Confidence: CONFIRMED, observed twice. Both instances were observed directly by the recording sessions, not inferred.
- Observed evidence: Transcribed as supplied by the owner, plus the recorder's own direct observations from the current segment.
  - The directory has no durable anchor for record identity. Ordinals are assigned by ALPHABETICAL POSITION in the filename, so every newly created file silently renumbers every file after it.
  - In the 2026-12-28 recording assignment, FOUR OF SIX update targets supplied by ordinal (#25, #27, #36, #37) did NOT resolve to the record the ordinal implied. Two earlier recording sessions had hit the same problem.
  - The writer resolved every target by CONTENT instead of by ordinal, which is why no mis-filed append occurred. That rescue depended on the writer having enough filename or subject detail to search by, which is NOT always available.
  - Recorder's direct observation this segment, confirming the drift is live and not theoretical: the record 2026-12-28-read-bytes-truncated-versus-io-error-branch-untestable.md cites "debt record #30" and states it was "confirmed to be ... by alphabetical ordinal". At the time it was written, ordinal 30 was 2026-12-28-janitor-has-no-public-entry-point-for-tests.md. That record now sits at ordinal 37. Ordinal 30 is now occupied by a completely unrelated file, 2026-12-28-dedup-gate-infers-content-stability-from-physical-identity.md, created during this same directory's growth. The same drift moved 2026-12-28-test-cache-disk-unguarded-front-back-after-size-assertion.md from ordinal 52 to ordinal 68.
  - IMPORTANT QUALIFIER on that last point, recorded so the harm is not overstated: the drifted "#30" citation did NOT actually mis-attribute anything, because that record also names the target FILENAME alongside the ordinal. The ordinal went stale; the filename rescued it. This is the mechanism that has so far prevented real damage, and it is a convention rather than a guarantee.
- Likely impact: Mis-attributed debt records, and loss of trust in the ordinal as an identifier. A future assignment that supplies only an ordinal, with no filename and no distinguishing subject detail, will silently append to the wrong record, and the wrong record will carry evidence belonging to a different issue. Because prior content is preserved rather than overwritten, the damage is a mis-attributed addendum that no later reader can detect without re-deriving the evidence from scratch.
- Why outside scope: It is a property of the recording process, not of the product, and no named product requirement depends on it. Recording the convention problem is itself a recordkeeping act, which is the only operation authorized in the segment that produced this record.
  General: This is an incidental finding surfaced during the recording task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Partial anchors that already exist, recorded because they change the severity

The owner asked whether a partial anchor already exists before this problem was recorded. It does, in three forms. None of them is a manifest or an index file, but together they explain why the damage has stayed bounded:

1. There is NO manifest, NO index file and NO README in tech-debt/. The directory contains only .md files: 0 non-.md entries observed directly on 2026-12-28. So there is no machine-readable list of record identities to consult.
2. There is NO numbering scheme in the filenames themselves. Every filename begins with a date and then a descriptive slug; no filename carries an ID, sequence number or revision. The date prefix does not disambiguate, since most records share 2026-12-28.
3. The DE FACTO anchor is the filename, and the directory already overwhelmingly uses it: 129 cross-references in filename form (2026-12-NN-slug.md) against only 2 bare-ordinal references anywhere in the directory, measured immediately before this file was written. Both of those bare-ordinal references also name the filename alongside the ordinal.

  AS-OF QUALIFIER on both figures, added so they are not misread as a current total: this record itself cites several filenames and quotes one bare ordinal, so recounting after this file exists gives 136 filename-form references and 3 bare-ordinal references across 76 files. The ratio is essentially unchanged, which is the point being made. Any future recount will differ again for the same reason, so treat these as a measurement of the convention at a point in time rather than a fixed property.

Consequence for severity, stated plainly: the convention problem is real and has caused wasted resolution work twice, but it has NOT yet caused a mis-attributed addendum, because the de facto filename convention has absorbed every instance. The risk is forward-looking and conditional on an assignment supplying an ordinal with no filename and no subject detail to search by.

## What is deliberately NOT done here

- No fix is proposed and no redesign of the convention is offered. This record reports the problem only.
- No existing file was renamed or renumbered. Renaming would break every cross-reference already written, including the 129 filename-form references counted above, and would convert a bounded forward-looking risk into immediate widespread breakage.
- The stale "#30" citation in 2026-12-28-read-bytes-truncated-versus-io-error-branch-untestable.md was left exactly as it stands. It is stale as an ordinal but correct as a filename reference, so editing it was not warranted and was not authorized.

Recorder's dedup note (2026-12-28, recording segment): checked this directory for an existing record on record identity, ordinals, numbering or the directory's own conventions before creating this file. Searches covered "durable anchor", renumber, "alphabetical position", "numbering convention", ordinal, manifest, index and README, both as filename patterns and as content sweeps. No existing record covers the convention problem. The nearest neighbours, all different subjects:
  - 2026-12-27-tech-debt-directory-not-gitignored.md concerns the directory's GIT TRACKING state and whether committing it is a leak. It is about where the records live in version control, not about how a record is identified. It also already carries two corrections of its own record count, which is adjacent evidence that counts and identifiers in this directory are handled inconsistently, but it does not describe the ordinal problem.
  - 2026-12-28-name-index-refresh-lookup-deferred.md carries a recorder's note that an assigned ordinal "#36" did not match the file's position. That note is a single instance of this problem, recorded in passing inside an unrelated record about refresh() lookup cost. It is not a record of the convention itself, and it cannot serve as one because it is filed under a product symbol.
A new file was created rather than an append, because no existing record has the convention problem as its subject.
