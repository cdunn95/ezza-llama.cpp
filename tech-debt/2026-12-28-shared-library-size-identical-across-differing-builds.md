# shared library size is byte-identical across builds whose source changed

> CORRECTED IN PART - 2026-12-28. The observation below is NOT retracted and still stands: the size did not move across three builds whose source changed, and that remains unexplained. What is corrected is the inference drawn from it. A later build moved this .so by 4344 bytes when real code was added, so the size IS capable of moving, and a build in which it does not move alongside a code-adding source change is still a genuine staleness signal. Do not read this record as "size is useless as a guard". See CORRECTION 2026-12-28 below.

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: a build and validation session on the development host, 2026-12-28. The exact task identifier for that session was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: build/bin/libllama-server-impl.so, and the CMake object build/common/CMakeFiles/llama-common.dir/file-lock.cpp.o used as the comparison point. No source file or symbol is implicated.
- Confidence: SUSPECTED. Unexplained at the build-system level. Not confirmed as a defect and not confirmed as benign.
- Observed evidence: Transcribed as supplied from the build session. The recorder did not re-derive it and ran no build.
  build/bin/libllama-server-impl.so reported a size of exactly 9673072 bytes across three consecutive builds at 2026-12-28 02:40:18 and 03:17:02 and one earlier, even though the source changed between them.
  Meanwhile build/common/CMakeFiles/llama-common.dir/file-lock.cpp.o shrank from 10048 to 9776 bytes in the same period, so the object file did change while the linked shared library did not.
  MITIGATING FACT, recorded explicitly: three regression tests flipped from failing to passing with unchanged assertions and unchanged check numbers, which is behavioural proof that the new code reached the test binary. The build session judged the size observation benign and did not investigate.
- Likely impact: if a stale artifact ever DOES reach a test, the size check alone will not reveal it, ~~and this observation weakens that guard~~ [CORRECTED 2026-12-28: this inference is narrowed, not confirmed. The size does move when real code is added, so an unchanged size alongside a code-adding source change remains a genuine staleness signal. See CORRECTION 2026-12-28.]. It does not establish that any current result is wrong; the behavioural flip above is the stronger evidence.
- Why outside scope: it is a build-system observation, and the change set was already verified behaviourally.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): searched the directory for records about stale artifacts or silent staleness. 2026-12-28-stale-skip-residual-cases.md is about a stale-entry skip inside refresh(), a different thing entirely. 2026-12-28-test-group-count-does-not-reconcile.md does record a live false-green risk from a stale build/bin/test-server-component binary checked via its strings, which is the closest thematic neighbour, but its subject is test-group count reconciliation and a stale test binary, not a shared library whose size stays identical while its object files change. No record covers this observation, so a new file was created rather than an append.

## CORRECTION 2026-12-28

Appended by a recordkeeping session on 2026-12-28. No product file, test, build, test run or git operation was performed for this correction, and no build was run to re-derive the figures below. They are transcribed as supplied from the subsequent build session.

- On the build of 2026-12-28 04:10, after two fixes added code to tools/server/server-cache-disk.cpp, libllama-server-impl.so moved from 9673072 to 9677416 bytes, an increase of 4344. server-cache-disk.cpp.o moved from 216520 to 220096, an increase of 3576. test-server-component.cpp.o moved from 1939888 to 1942104.
- This does NOT refute the original observation. The original observation was that the size did NOT move across three builds in which the source did change. That still stands as unexplained.
- What the new evidence establishes is narrower and more useful: the size is capable of moving, and does move when real code is added. So a build in which the size does not move, alongside a source change that adds code, remains a genuine staleness signal.
- Confidence in the original concern is therefore UNCHANGED, but the record should not be read as "size is useless as a guard". It is useful, and this is the first positive evidence that it works.
- Status of the original anomaly: still unexplained, still deferred.

### Status note

- The Status line above is intentionally left as DEFERRED - requires explicit user dispatch, and the Confidence line is intentionally left as SUSPECTED. Nothing in this correction resolves the anomaly; it only bounds how much weight the size observation carries.
- Nothing above was deleted or reworded. The single superseded clause is struck through in place in the Likely impact field, following the convention in 2026-12-27-tech-debt-directory-not-gitignored.md.
