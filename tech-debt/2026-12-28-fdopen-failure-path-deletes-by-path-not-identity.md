# The fdopen() failure path deletes by path rather than by identity

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Design work on the cache-disk change set, in which a senior review returned four confirmed defects (D1-D4). Those four are being fixed in scope and are NOT debt; this record is incidental material surfaced by that design work. A precise task identifier was not supplied to the recorder.
- Affected path / symbol: tools/server/server-cache-disk.cpp, the fdopen() failure path in the tmp-open region of write_job_to_disk().
- Confidence: CONFIRMED as a code fact. The exposure window is very narrow.
- Observed evidence: Transcribed as supplied.
  - On fdopen() failure the code calls raw fs::remove() instead of remove_tmp_owned().
  - At that point the fd was created by this process under O_EXCL, so no COOPERATING writer holds the name.
  - The exposure requires a NON-COOPERATING replacement - an old binary, or a foreign process - to unlink and re-create the path in the window between close_fd(fd) and fs::remove.
  - fdopen failing after a successful open is essentially ENOMEM or EMFILE.
- Likely impact: A non-cooperating process's file could be deleted.
- Why outside scope: It is not one of the four defects under active fix, and the window is narrow.
  General: This is an incidental finding surfaced during the design work for the cache-disk change set (defects D1-D4). It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## The specified fix, recorded so it is not rediscovered

A fix has been specified during the design work but has NOT been applied. It is recorded here in substance so a future segment does not have to re-derive it:

  fstat(fd, ...) before closing, then remove_tmp_owned(path_tmp, identity, true)

The point of the change is to capture the on-disk identity while the fd is still open, and then remove through the identity-checked helper instead of by bare path. The recorder did not apply, compile or test this.
