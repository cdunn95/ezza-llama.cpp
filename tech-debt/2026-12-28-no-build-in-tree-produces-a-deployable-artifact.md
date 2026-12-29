# No build directory in this tree can produce a deployable artifact for the target hardware; every one is CPU-only

- Date: 2026-12-28
- Status: DEFERRED - requires explicit user dispatch
- Originating task: UNKNOWN - no task identifier or scope statement was supplied to the recorder for this finding. It was reported by an engineer working on 2026-12-28 and classified deferred by that engineer. Not being fixed in scope.
- Affected path / symbol: build/, build-baseline/, build-obs/, build-qwen4/, build-tsan/ - the CMake configuration of all five. Secondarily the build host itself (ggml/src/ggml-hip/CMakeLists.txt requires a ROCm-equipped host).
  LINE NUMBERS GIVEN BELOW ARE CMAKE CACHE LINE NUMBERS, POINT-IN-TIME AND UNRELIABLE. The configuration state, not the line numbers, is the durable part. The recorder opened none of these files and ran no build.
- Confidence: CONFIRMED THREE INDEPENDENT WAYS (cache, symbols, linkage), which matters because a CMake cache can be stale. The host-capability claim is CONFIRMED BY OBSERVATION.
- Observed evidence: Transcribed as supplied. The recorder built nothing and ran no toolchain command.

  CACHE: `GGML_CPU:BOOL=ON` (line 381), `GGML_HIP:BOOL=OFF` (462), `GGML_CUDA:BOOL=OFF` (402), `GGML_VULKAN:BOOL=OFF` (650), and the authoritative summary `GGML_AVAILABLE_BACKENDS:INTERNAL=ggml-cpu` (1113). ALL FIVE BUILD DIRECTORIES REPORT THE SAME.

  SYMBOLS: `ggml_backend_cpu_reg` is the ONLY backend-registration symbol defined in any artifact. NO `_hip_reg`, NO `_cuda_reg`, NO `_vulkan_reg`.

  LINKAGE: `ldd` and `objdump -p` on `llama-server` show NO `libamdhip64`, NO `librocm-*`, NO `libcuda`, NO `libvulkan`. `GGML_BACKEND_DL=OFF`, so backends are linked at BUILD TIME and a missing `libggml-hip.so` CANNOT be picked up later.

  The three methods agree, so the conclusion does not rest on the cache being current.

- Likely impact: Every artifact this tree can produce is CPU-only. None can serve the owner's ROCm/MI50 inference host.

## The build host cannot produce one either

This host has a single NVIDIA RTX 3060, NO AMD GPU, NO `/dev/kfd`, NO `/sys/class/kfd`, NO `/opt/rocm`. `ggml/src/ggml-hip/CMakeLists.txt` does `find_package(hip REQUIRED)` and WOULD FAIL IMMEDIATELY.

So this is not a misconfiguration that can be corrected in place. A ROCm build MUST happen on a ROCm-equipped host, or via `.devops/rocm.Dockerfile`.

That Dockerfile is itself the subject of 2026-12-28-rocm-dockerfile-omits-gfx906-from-amdgpu-targets.md, recorded the same day: its default `AMDGPU_TARGETS` omits gfx906. The two records are INDEPENDENT and BOTH must hold before a usable image exists. Neither one's fix implies the other's. Do not read the gfx906 record as covering this one, or this one as covering that.

## What is NOT defective - recorded so nobody "fixes" it

THE HIP BACKEND SOURCE IS PRESENT AND INTACT.

- `ggml/src/ggml-hip/` contains ONLY a `CMakeLists.txt`, which is UPSTREAM'S NORMAL DESIGN: it recompiles `ggml/src/ggml-cuda/*.cu` for HIP. The absence of other files there is not a gap.
- All 365 files under `ggml/src/ggml-cuda/` are PRESENT and CLEAN at the baseline commit.

THIS IS A CONFIGURE-TIME GAP, NOT A STRIPPED FORK. A reader who sees a nearly-empty `ggml-hip/` directory should not conclude code was removed, and should not attempt to restore anything.

## The quiet failure mode - the part most worth recording

These CPU-only binaries WOULD LOAD AND RUN on a ROCm host. They would enumerate ZERO GPU devices and FALL BACK TO CPU. THEY WOULD NOT FAIL LOUDLY.

This is the operationally dangerous property. A deploy that copies a local build to the inference host would appear to succeed: the process starts, the server answers, and it silently serves from CPU. Nothing errors, so nothing prompts anyone to check. Any deployment procedure built around "it started" gives false assurance here.

## Two portability constraints on the existing artifacts

  - GLIBC FLOOR: the highest required symbol version is GLIBC_2.38 (libllama, libggml-base, libggml-cpu); `llama-server` itself needs GLIBC_2.34. Built against glibc 2.39 on Ubuntu 24.04. A ROCm host with glibc BELOW 2.38 CANNOT LOAD THEM. The fork's own ROCm image pins Ubuntu 24.04, so IT SATISFIES THIS.

  - `RUNPATH` is the ABSOLUTE path `/home/cdunn/projects/llama.cpp/build/bin`, WELDED INTO THE BINARY. Copying it to another host without that path existing means IT WILL NOT START AT ALL.

These are separate constraints with different symptoms: a glibc shortfall fails at load with a version error, while a RUNPATH mismatch fails on a missing shared object. Both are silent-free in the sense that neither is guarded by anything in the build.

## Scope note: this does NOT invalidate the persistent-KV work

The disk cache tier, the permit pool, the writer loop and the admission scheduler are BACKEND-AGNOSTIC - filesystem and IPC, with no ggml backend code involved. Component tests validate that logic on ANY backend.

THE GAP IS ABOUT THE DEPLOYABLE ARTIFACT, NOT THE LOGIC. Work on those components is not undermined by the absence of a HIP build, and no finding in them should be reclassified because of this record. Equally, nothing in them should be read as evidence that the artifact gap is closed.

## Not determinable from the repository

THE OWNER'S ACTUAL DEPLOYMENT PATH TO THE INFERENCE HOST IS NOT DETERMINABLE FROM THIS REPOSITORY. There is no deploy script, no CI workflow, and ZERO OCCURRENCES OF "ai-server" ANYWHERE IN THE REPO.

This was ESCALATED TO THE OWNER. Until that answer exists, this record cannot state whether the gap is live in production or merely latent, because the deployment path is unknown. A reader who learns the actual path should update this record rather than a successor.

- Why outside scope: Building for ROCm requires a ROCm-equipped host or the Docker image, which is an infrastructure and deployment decision. The owner executes all deployment manually and controls build configuration, so WHERE and HOW a deployable artifact is produced is THE OWNER'S DECISION, not a repair this directory can make.
  General: This is an incidental finding surfaced during investigation of the originating task. It is not required for any of the user's named deliverables, and the requested outcomes remain correct without it.

## Not to be done from this record

- Do not "fix" `ggml/src/ggml-hip/` by adding files. A lone CMakeLists.txt is upstream's design and is correct.
- Do not treat this as a stripped fork or missing source.
- Do not copy a local build directory to the inference host. It is CPU-only, and the RUNPATH will not resolve there.
- Do not conclude from a server starting on the inference host that GPU backends are in use. The quiet failure mode above says otherwise.
- Do not reconfigure these build directories on the strength of this record. Five directories are in active use by other engineers, including a running build.

Recorder's dedup note (2026-12-28, recording segment): checked this directory before creating this file. Searches covered `GGML_HIP`, `backend`, `CPU-only`, `RUNPATH`, `glibc`, `deployable`, `GGML_CUDA`, `artifact`, `build-baseline`, `build-obs`, `build-qwen4`, `build-tsan`, `GGML_AVAILABLE_BACKENDS`, `ggml-cpu`, `ggml_backend_cpu_reg`, `amdhip64`, `find_package(hip`, `libggml-hip`, `3060`, `/dev/kfd` and `backend-agnostic`.

`GGML_HIP`, `RUNPATH`, `deployable`, `GGML_CUDA`, `backend`, all five build-directory names, `GGML_AVAILABLE_BACKENDS`, `ggml_backend_cpu_reg`, `amdhip64`, `find_package(hip`, `libggml-hip`, `3060`, `/dev/kfd` and `backend-agnostic` ALL returned ZERO hits. NO existing record covers this subject. A new file was created rather than an append.

The two terms that did hit, both checked and both rejected:
  - `CPU-only` hits 2026-12-28-name-index-refresh-lookup-deferred.md, in a quoted deferral line reading "Medium effort, its map must stay atomic with every entry mutation, CPU-only benefit, N unknown." That is the phrase "CPU-only benefit" used as shorthand for a benefit confined to CPU paths in a performance argument. Nothing to do with build backends. False positive on meaning, not on matching.
  - `glibc` hits 2026-12-28-new-warning-ignored-attributes-on-file-ptr-alias.md, at "glibc's `stdio.h` attaches `__attribute__((dealloc))` to `fclose`." That is a compiler-warning subject. It shares only the library name with the GLIBC_2.38 symbol-version floor recorded here.

The `artifact` term hit five records (build/bin superseded generations, commit-message red-test counting, expected-red marker registration, test-656 count-two evidence, shared-library size identical across builds). ALL FIVE are about build hygiene or test evidence and NONE concerns which backends a build enables. The closest in subject matter, 2026-12-28-build-bin-accumulates-superseded-shared-object-generations.md, is about stale .so generations accumulating in build/bin - a cleanliness problem in a tree that already has CPU-only backends. It presupposes the configuration this record questions.

No fix is proposed, implied or admissible from this record beyond establishing the owner's deployment path.