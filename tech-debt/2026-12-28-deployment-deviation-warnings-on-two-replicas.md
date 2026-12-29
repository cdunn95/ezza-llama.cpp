# deployment deviation warnings on two replicas, cause not investigated

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: read-only check of the live log service after a deployment, 2026-12-28. The exact task identifier for that session was not supplied to the recorder; marked UNKNOWN.
- Affected path / symbol: not identified. No source path or symbol was supplied. The log prefixes "warn_deviati" and "deficit" are truncated in the log output and were not mapped to source by the recorder.
- Confidence: CONFIRMED observed. Cause NOT investigated.
- Observed evidence: Transcribed verbatim from the log, as supplied. The recorder did not re-derive it.
  "warn_deviati: model 'engineer' replica 2: --mmproj-device 'none' matches neither the assigned device 'ROCm3' nor the model device, the ref stays fixed"
  "warn_deviati: model 'orchestrator' replica 0: --mmproj-device 'none' matches neither the assigned device 'ROCm0' nor the model device, the ref stays fixed"
  "deficit: model name=engineer: the footprint on device ROCm3 is projected from the replica 0 measurement, not measured there"
  "deficit: model name=engineer: the footprint on device ROCm4 is projected from the replica 0 measurement, not measured there"
- Likely impact: UNKNOWN. The footprint projection warning suggests device placement is being estimated rather than measured for some replicas. The recorder did not investigate and draws no further conclusion.
- Why outside scope: deployment configuration on the main machine, unrelated to the cache change set.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

Recorder's dedup note (2026-12-28, recording segment): no existing record matches this component or symptom. Searches for "deviat", "mmproj" and "footprint" across the directory returned no hits before this record was created.

## ADDENDUM 2026-12-28 - source path identified for one of the two emitters

Appended by a recordkeeping session on 2026-12-28. No product file, test, build or git operation was performed. Nothing above was deleted or reworded.

- The Affected path / symbol line above says "not identified". One of the two emitters is now located: tools/server/server-models-sched.cpp, the SRV_WRN emitting "the footprint on device %s is projected from the replica 0 measurement, not measured there", inside the deficit-reporting block.
- The two quoted warnings are DISTINCT emitters in DISTINCT files. They are not the same warning reported twice, and this record should not be read as describing one site.
- The other emitter, the mmproj-device warn_deviati line, remains unidentified. The recorder did not search for it.
- Confidence: CONFIRMED, as supplied by the reporting engineer. The recorder did not open tools/server/server-models-sched.cpp.
- Why recorded rather than filed separately: the current scope directs that the projected-versus-measured distinction be PRESERVED, so this emitter was deliberately left alone. Impact is none known. Filing it as its own record would duplicate this record's subject.
