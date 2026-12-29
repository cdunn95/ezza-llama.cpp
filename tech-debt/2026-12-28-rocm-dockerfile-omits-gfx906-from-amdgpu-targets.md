# The documented ROCm Dockerfile omits the fork's target architecture gfx906 from AMDGPU_TARGETS

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - no task identifier or scope statement was supplied to the recorder for this finding. It was reported by an engineer working on 2026-12-28 and classified deferred by that engineer. Not being fixed in scope.
- Affected path / symbol: .devops/rocm.Dockerfile:47, the `ARG ROCM_DOCKER_ARCH` default, which is passed as `-DAMDGPU_TARGETS`. Secondarily .devops/rocm.Dockerfile:4 (`ARG ROCM_VERSION=7.2.1`) and FEATURES.md:10-11, for the related version question below.
  LINE NUMBERS ARE POINT-IN-TIME AND UNRELIABLE. The mechanism, not the line numbers, is the durable part.
- Confidence: SPLIT. The gfx906 omission is CONFIRMED BY DIRECT FILE READ. The ROCm version conflict is SUSPECTED, and is marked as such throughout - see below.
- Observed evidence: Transcribed as supplied. The recorder did not build anything and performed no ROCm compatibility research.

  .devops/rocm.Dockerfile:47 defaults:

      ARG ROCM_DOCKER_ARCH='gfx908;gfx90a;gfx942;gfx1030;gfx1100;gfx1101;gfx1102;gfx1151;gfx1150;gfx1200;gfx1201'

  gfx906 IS ABSENT from that list, and this value is passed as `-DAMDGPU_TARGETS`.

  Meanwhile FEATURES.md documents the fork's intended build as:

      cmake -B build -DGGML_HIP=ON -DGGML_HIP_GRAPHS=ON -DGGML_HIP_RCCL=ON -DLLAMA_OPENSSL=ON \
            -DAMDGPU_TARGETS=gfx906 -DCMAKE_BUILD_TYPE=Release -DHIP_COMPILER=clang \
            -DCMAKE_CXX_FLAGS="-O3 -Wno-unused-command-line-argument"

  and FEATURES.md OPENS by describing gfx906 (VEGA20) kernel tuning and weight repack as the fork's hardware-specific work, for MI50 / MI60 / Radeon VII class GPUs.

  So the two documents disagree about the fork's own target, and the Dockerfile - the one that produces a buildable image - is the one that omits it.

- Likely impact: A ROCm image built from this Dockerfile WITH DEFAULTS would not emit gfx906 kernels, so MI50 hardware would not be served by it. Anyone building the image without overriding `ROCM_DOCKER_ARCH` gets an image that does not support the architecture the fork exists to tune.

## The related version question, SUSPECTED and not confirmed

.devops/rocm.Dockerfile:4 pins `ARG ROCM_VERSION=7.2.1`, while FEATURES.md:10-11 notes that gfx906 is DEPRECATED in ROCm 7.x.

CONFIRMED: both statements EXIST in the files. That much is a direct read and is not in doubt.

SUSPECTED: that they CONFLICT IN PRACTICE. NO ROCm compatibility research was performed for this record and NO version support was verified. Whether gfx906 is still buildable under ROCm 7.2.1 despite the deprecation note, whether the deprecation affects runtime, kernel generation or only support status, and whether 7.2.1 is a good pin at all - ALL UNKNOWN.

This is recorded as a question, not a finding. A reader who resolves it has new information, not a correction to this record. Note the direction of the interaction: IF gfx906 is genuinely unsupported under 7.x, then adding it to the default list would not be a sufficient fix, and the version pin becomes part of the same decision. That possibility is NOT established and must not be assumed.

- Why outside scope: The owner executes ALL DEPLOYMENT MANUALLY and controls build configuration. Changing a build target is THE OWNER'S DECISION. The recorder has no visibility into how the owner builds or whether this Dockerfile is on their path at all.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Not to be done from this record

- Do not add gfx906 to the default `ROCM_DOCKER_ARCH` on the strength of this record. It is an owner decision about build targets.
- Do not treat the ROCm version point as confirmed. It is suspected, and no compatibility research was done.
- Do not assume FEATURES.md is authoritative over the Dockerfile or vice versa. This record reports that they disagree; it does not adjudicate which is current.

Recorder's dedup note (2026-12-28, recording segment): checked this directory before creating this file. Searches covered `rocm`, `gfx906`, `AMDGPU_TARGETS`, `Dockerfile`, `MI50`, `HIP` and `VEGA20`.

`gfx906`, `AMDGPU_TARGETS`, `Dockerfile`, `MI50` and `VEGA20` ALL returned ZERO hits. A case-insensitive `HIP` search returned 25 files, but EVERY ONE IS A SUBSTRING FALSE POSITIVE - the recorder checked rather than assuming, and the matches are "ownership" (12), "Relationship"/"relationship"/"relationships" (15), "shipped"/"ships"/"shipping"/"ship"/"SHIPS" (8) and "membership" (3). A word-boundary search for `HIP` and for `GGML_HIP` returns ZERO files. So there is no existing record about the HIP backend, ROCm builds or this Dockerfile.

The one real `rocm` hit, read and rejected: 2026-12-28-deployment-deviation-warnings-on-two-replicas.md quotes production warning lines in which device names are `ROCm3`, `ROCm0` and `ROCm4`. That record is about `--mmproj-device 'none'` not matching an assigned device, and about a footprint being projected from another replica's measurement. It treats the ROCm device names as given environment facts. This record is about which GPU architecture the build targets. Different subject: one is a runtime device-naming mismatch in a log line, the other is a compile-time target list in a Dockerfile.

A new file was created rather than an append.

No fix is proposed, implied or admissible from this record beyond the owner's decision on build targets.