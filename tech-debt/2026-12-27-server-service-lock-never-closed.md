# server_service holds its directory lock for the process lifetime and never closes it

- Date: 2026-12-27
- Status: DEFERRED - requires explicit user dispatch
- Originating task: Persistent-KV performance remediation, cdunn95/ezza-llama.cpp fork. Baseline HEAD 5e6b4846d930e2b085366158e0ca121adf202403. Goal: 4+ concurrent replicas over long sessions without manual cache deletion or restarts. Phase 2 implements patches P1-P7.
- Affected path / symbol: server-service.cpp around :241-242 (creation and acquisition) and server-service.h around :89 (the documented contract). Symbol: the server_service lock member.
- Confidence: CONFIRMED that the instance is acquired and never closed. The consequential claim - that no other thread touches that instance - is UNVERIFIED and is currently being checked by an independent lane. Recorded as unverified; not investigated.
- Observed evidence: Transcribed from a design lane's hazard analysis. Line numbers are approximate and were not verified by the recorder. Quote: "server_service holds its lock for the process lifetime. server-service.cpp:241 creates the mutex, :242 acquires it, and server-service.h:89 documents 'held until the process exits'. It is never closed."
- Likely impact: A planned fix to common/file-lock.cpp adds a hold flag set on successful acquire() and cleared only in close(). For a never-closed instance the flag stays set for the process lifetime. If any other thread were to acquire that same instance, it would BLOCK until cancellation instead of silently succeeding as it does today. That converts silent corruption into a hang, at startup, in server-service.
- Why outside scope: The observation surfaced during design work on the double-hold fix, which is authorized work in a different file. Assessing the blast radius of that fix on server_service is part of that fix's own verification, not a defect in server_service itself. Recorded here so the dependency is not lost if the fix proceeds.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.
