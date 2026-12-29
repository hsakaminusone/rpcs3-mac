# METAL4-OPEN-TODO — consolidated open items

**Baseline:** `metal4-dev` at `d8d6fd14e` (2026-12-29), plus the current
working-tree JIT and flexible-pipeline teardown fixes in the same pass, and the
untracked `rpcs3/tests/test_ppu_partial_store.cpp` noted below. Refreshed
2026-12-29 after Review XII and its follow-up passes; the suite is green at 879
passed, 1 disabled.

**Sources audited:** all documents in `docs/research/review/`
(`METAL4-BACKEND-REVIEW.md`, `-PART2`, `-PART3`, `-FINAL`, `-VI`, `-VII`,
`-VIII`, `-IX`, `-X`, `-XI`, `-XII`, `CPU-NATIVE-REVIEW.md`,
`APPLE-SILICON-REARCHITECTURE.md`), the design notes
(`METAL4-TODO.md`, `DESIGN-REMAINING.md`, `DS-STROBE-INVESTIGATION.md`) and the
experiment results under `docs/research/metal4/experiments/`. The Review XII §8
corrections are incorporated below.

This is a snapshot of **what is still open**, including items from older review
docs that later reviews did not restate. It is not a fresh code review and it
does not claim that every item below was re-verified line by line at this HEAD;
each row records the evidence/location from the audit and the work that remains.
`DS-STROBE-INVESTIGATION.md` was not modified.

**Status rule:** a row leaves this file only when the fix/measurement is landed,
tested, and (where required) verified on device. Rows marked **stale doc** need a
documentary refresh, not a code change.

---

## 1. Open code defects

| ID | Area | Evidence at HEAD | What remains |
|---|---|---|---|
| **ST-6 / MTLSync self-fault workaround** | ZCULL/protected-page sync | `rpcs3/Emu/RSX/MTL/MTLSync.cpp` still documents that the RSX thread faults on its own protected page every frame; the flush runs in place because waiting stalls the run (known 16K-page ZCULL issue, upstream #19610). The level-4 `fault-rsx-thread-trace` probe logs the first 32 RSX-thread fault call chains. | Identify the faulting access with a 16K-page trace/device run, then remove the workaround by fixing the owning range/access. Runtime tracing required. |
| **H-4 giant functions/files (deferred)** | Code health | `MTLCommandRecorder.cpp`, `MTLDrawEmit.cpp`, `MTLDrawPrepare.cpp`, `MTLGSRender.cpp` and `MTLPresentFrame.cpp` remain large; pure decisions and stage helpers were already extracted into `MTLDrawStages.h`/`MTLPassGraph.*` and the diagnostics are bounded/excised. | Do not perform a blind structural refactor without runtime verification. The next feasible split is stage-by-stage (`end_draw`, `emit_geometry`, `present_frame`) with `build-tests/bin/rpcs3_test` green and a device run (or the replay harness) after each step; revisit after T-13/T-14. |
| **XII-22 LLVM SPU spill** | CPU / SPU codegen | Some SPU blocks still fail with `Cannot scavenge register` (#19801); upstream maintainers say it needs an LLVM change. The `preserve_none` conversion (XII-17/18) removes the AArch64 `ghccc` trampoline trap, but does not by itself fix this block. | Keep the retry without `TBL2`/`TBX2`; reproduce on a failing block's IR with `llc` before relying on a `preserve_none` fix. Upstream-dependent until then. |

The remaining code-defect and code-health rows from the previous snapshot have
landed, been closed with a recorded decision, or been audited; see §8. Review
XII's GPU findings XII-1..XII-16 and CPU findings XII-17..XII-21 and XII-24 are
implemented and covered by unit/static tests in the current tree; device
validation remains tracked in §7. ST-6 is runtime-blocked, H-4 is a documented
deferral, and XII-22 remains upstream-dependent.

---

## 2. Tests to add or wire

| ID | Test | Evidence | What remains |
|---|---|---|---|
| **T-H3a/T-H3b** | STVLX/STVRX byte-exactness and race tests | `rpcs3/tests/test_ppu_partial_store.cpp` exists **untracked** in the working tree and is not listed in `rpcs3/CMakeLists.txt`. Translator implementation exists at `PPUTranslator.cpp:4020,4063`. | Land the test through its owner, add it to CMake, and keep it out of unrelated commits until then. It cannot build/run in CI while untracked/unlisted. |
| **T-13** | Full GPU upload → sample → readback harness | Only `test_rsx_metal4_device_lifecycle.cpp:208,252` (`DeviceQueueAndEmptyCommitSmoke`) exists; no full harness. | Build one device-backed test binary reused for packed formats, view retirement, readback clamp, dual-timeline fake event, sampler fields and heap-count stat. |
| **T-14** | Golden-image cross-backend diff | No golden references/replay test found. | Headless capture replay rendering N frames on Metal and Vulkan (MoltenVK or KosmicKrisp); compare present source per channel with a tolerance mask; store references under `rpcs3/tests/data/rsx/`; run on the macOS runner. |
| **T-17** | AOT `.mtl4-json` pipeline export | Absent. | Add the debug action that walks `program_cache` and writes each `MTL4RenderPipelineDescriptor` as `.mtl4-json` for offline `metal-tt` archives. |
| **T-18** | Shared `gcm_format_desc.h` | `rpcs3/Emu/RSX/Common/gcm_format_desc.h` exists with 27 format entries and round-trip tests in `test_rsx_metal4_format_roundtrip.cpp`. The remaining gap is backend use: `guest_argb_bits` is test-only and no backend derives its swizzle/layout from the shared table yet. | Wire the shared description into the Metal/Vulkan/GL format mapping so `{host_format, swizzle}` comes from `guest_argb_bits`; keep the round-trip test as the guard. |
| **T-H4** | IBTC / exec-table patch test | No test; IBTC is not merged. | Only relevant if IBTC is merged; check counter first and add patch test with the merge. |
| **T-4 / T-5 partial** | Pipeline jobs / heap coalescing / upload-ring cap and presize | `pipeline_jobs` is covered at `test_rsx_metal4_state.cpp:2688`; heap coalescing/retire at `test_rsx_metal4_device_lifecycle.cpp:330`; pure ring rounding/alignment/overlap edges are covered in `test_rsx_metal4_state.cpp`; the device-backed upload-ring cap, spill and presize floor are covered in `test_rsx_metal4_device_lifecycle.cpp` (`MTLCommandRecorderUploadRing`). | Remaining coverage is device/ring concurrency; that stays open. |

**Review XII regression coverage now in the suite:** `PpuDefaultNan.*`
(XII-3), `PpuRegionLength.*` (CPU region-length histogram), `JitRegion.*`
(single MAP_JIT reservation and x64 wx-commit reuse/concurrency),
`PageProtectionTable.*` and `TextureProtection.*` (XII-4/XII-11 release
ownership), `MTLPresentPacer.*` (XII-8), `MTLFlexiblePipelineCache.*` (XII-7,
including tier-two shutdown), `MTLMetalFx.*` (XII-13),
`StreamSnapshotPolicy.*` (XII-1 snapshot policy), and the shared
`gcm_format_desc` round-trip test (T-18). These are unit tests; the
device-backed race and visual checks remain in §7.

**Already covered (do not duplicate):** T-1, T-3 (flush-queue wait outcomes,
loss/stop interruption and concurrent producers in
`test_rsx_metal4_scheduler.cpp`), T-6 (device-backed stream-ring forced grow
bumps generation in `test_rsx_metal4_device_lifecycle.cpp`), T-11 (upload-span
table across 2-D, cube, mip, 3-D and compressed/expanded shapes in
`test_rsx_metal4_texture_types.cpp`), T-16 (per-draw clause debug groups under
`MTL_DEBUG_LOGS` with a static label table, and the screenshot key arming the
next presented frame's Metal capture through the excised capture path),
T-B2, T-B4, T-B5, T-B7, T-B9,
T-15, T-19 were found present/verified: matrix/step-cap tests
(`test_rsx_metal4_interpreter.cpp:80-135`), source-order (`:63-74`), generator
hash with bump message (`:542-575`), retire queue
(`test_rsx_metal4_state.cpp:1691-1720`), carry
(`test_rsx_metal4_scheduler.cpp:2081`), stop-aware wait (`:2589`), validation
env (`.github/workflows/rpcs3.yml:133-134`), experiment sources/results under
`docs/research/metal4/experiments/`.

---

## 3. Design workstreams and decisions

| ID | Workstream | Evidence / state | Next step |
|---|---|---|---|
| **REVIEW IX S-2 / MS-2** | Pass merging, tile shaders and imageblocks | No `MTL4TileRenderPipeline` or `imageblock` code found. Only memoryless transients exist from the store-plan work. | **Decision (2026-12-24):** deferred behind the PF-18 gate (C-1, C-5, PF-5, PF-6, PF-17). First step after the gate is pass/node-count measurement on Demon's Souls; programmable blending and tile memory follow only if pass boundaries dominate. No code started. |
| **REVIEW IX S-5 / MS-6** | Replay-based regression harness | No end-to-end capture replay test; only unit scheduler/ref tests. | **Decision (2026-12-24):** pursued as the safety net, gated on T-13/T-14 device and golden-image harness. Captures stay in a private bucket; add synthetic hazard captures and Apple-silicon CI when the runner exists. No replay code in this pass. |
| **REVIEW IX S-7 / MS-3** | Direct shader emission | Bounded interpreter and S-1 flexible pipelines are present; direct emission not started. | **Decision (2026-12-24):** deferred. Keep the current GLSL → SPIR-V → MSL path and interpreter baseline; revisit after the replay harness and measurements show front-end/translation cost beyond S-1 and archives. CPU validation/tile-cost work can be evaluated separately. |
| **REVIEW IX S-8** | Indirect command buffers for repeated draw streams | No `MTLIndirectCommandBuffer` usage found. Optional. | **Decision (2026-12-24):** deferred optional experiment after S-2/MS-2 and replay; measure stable-key CPU encode savings before committing. |
| **PF-18** | Whole-frame render graph | Not implemented; decision recorded in REVIEW VII. | **Decision (2026-12-24):** deferred until C-1, C-5, PF-5, PF-6 and PF-17 land. If pursued, record draw packets per pass and compile behind a dev flag, measuring `pass_restarts` and store bytes. |
| **Stale design docs** | `DESIGN-REMAINING.md`, `METAL4-TODO.md` | Refreshed 2026-12-29 for Review XII: both carry an updated status banner and current test count, landed clusters/rows record the Review XII evidence (snapshot streams, page-protection table, flip-cadence pacer, tier-two pipelines, JIT reservation), runtime-only rows retain `needs run` markers, and F9/ST-6/H-4 remain honestly open or deferred. | No further work in this pass. Keep them as design/evidence references; use this file as the live checklist. |

---

## 4. Settings and UX gaps (REVIEW VII §7)

| ID | Gap | Evidence | What remains |
|---|---|---|---|
| **S-6** | Invariance and Pipeline Archive are user-visible on Apple | Closed: gated behind the developer-mode debug tab (`5f6a3fb2c`). |
| **S-7** | Metal Diagnostics Overlay is a separate setting | Closed: folded into the performance overlay detail level (`644a0caa0`). |
| **S-8** | Memory budget is separate from VRAM allocation limit | Closed: merged into the unified GPU memory limit (`d3a435554`). |
| **S-9** | No “Clear Metal cache” action | Closed: game-list action added (`554b3f218`). |
| **S-11** | Missing dev-only settings | Closed: dev-only settings and workaround table added (`af5b99e26`, includes H-15 and S-4 deletion in `1195a37a7`). |
| **S-5 capture leftover** | `metalCaptureGroup` compile break | Closed: stale `settings_dialog.cpp` reference removed. |

**Closed settings (do not re-open):** S-1 (Hardware ColorSpace Remapping),
S-2 (Force High Precision Z greyed under Metal with tooltip,
`settings_dialog.cpp:892-922`), S-3 (RenderDoc Compatibility mapped to capture),
S-10 (MetalFX spatial scaling, `MTLUpscaleMetalFX.{h,cpp}`, plus XII-13 bounded
scaler cache/resize stability). **S-4** (legacy fast-math toggle) was closed by
deleting the toggle in favour of the shader precision/math path (`1195a37a7`);
legacy config values are migrated by XII-15. These settings IDs are distinct
from Review IX's S-1/S-4 (flexible pipelines/pacer) noted in §8.

---

## 5. CPU / process gaps

| ID | Item | Evidence | What remains |
|---|---|---|---|
| **CPU-16** | `os_workgroup` for frame-deadline threads | No `os_workgroup` code in the tree. | Research whether a display-link workgroup can be joined from non-audio threads on macOS 27; if viable, replace per-frame deadline polling/priority work. |
| **CPU-17** | Merge or drop the rest of `cpu-native-p1` | Remaining: IBTC, STVLX/STVRX merge-store, 1 MiB gateway slab, non-volatile direct tier, PPU cache v10 sidecar. Merged/tested already: subpage map, page index, region scan. `test_ppu_partial_store.cpp` is the uncommitted STVLX/STVRX test. | Decide each item explicitly; require a counter/measurement before merging IBTC or the tier sidecar; land the partial-store test through its owner. |
| **CPU-10** | Fault-site backpatching | No code found. | Implement or explicitly reject; coordinate with CPU-17/write-tracking direction. |
| **CPU-12** | PPU region translator frontend | Frontend built but not consumed by the translator (`PPUTranslator.cpp:1125` is only a comment); behind default-OFF `RPCS3_CPU_NATIVE_TIER` (`CMakeLists.txt:47`). | Wire the frontend or keep it off the release path until consumed; measure before enabling. |
| **CPU-19** | CPU measurement protocol | Process/measurement artifact is not complete. | Produce the repeatable protocol (two machines: <=4 P-cores and Pro/Max; three title classes; fps/1%/0.1% lows, frame histogram, PPU/SPU utilization, reservation misses, `powermetrics --samplers cpu_power`; Instruments System Trace; controlled cache state, 3+ runs, median/spread). Runtime-only. |
| **CPU-14** | Game Mode runtime confirmation | Plist keys (`LSApplicationCategoryType`, `LSSupportsGameMode`) are present. | Confirm on device that the Game Mode menu-bar icon appears in native fullscreen. |
| **CPU-15** | PGO for release builds | `USE_PGO` CMake option present (`CMakeLists.txt:33-129`). | No open code item unless release builds are shown to miss PGO; verify option is actually used in release CI. |
| **C5-1** | Role-based thread QoS | Review XII §14.7: `SCHED_RR 99` is gone and `set_native_priority` moves between QoS classes, but `thread_base::start` still starts every thread at `USER_INTERACTIVE` (`Utilities/Thread.cpp:2735`). | Assign roles (compile/cache/log at `UTILITY` or `USER_INITIATED`), then measure 1% lows on 4-P-core machines before claiming a gain. |
| **C5-2/C5-3** | Apple perflevel-aware counts | `AArch64Common.cpp:285-297` logs perflevel counts; `SPUThread.cpp` still has fixed thresholds such as `get_thread_count() >= 12`. | Take worker counts/defaults from `hw.perflevel*`; replace fixed thread-count tests with perflevel-based ones. |
| **C5-4/C5-5** | Wait loops and frame-deadline workgroup | Yield/spin audit remains (Review XII §14.7 C5-4); `os_workgroup` remains CPU-16 research. | Audit SPU/PPU wait loops against park/wake cost; do not reintroduce `wfe`; evaluate `os_workgroup` only after SDK check. |
| **CPU-3/5/8/11/13** | CPU-native/wait fixes | Verified done: `switch_thread()` yield (`SPUThread.cpp:57-60`), subpage map, FPCR.DN/default-NaN (`util/simd.hpp:565-630`), Apple affinity skip. | Do not re-open; keep coverage in the replay/CPU tests. |
| **XII-17/18/19/20/21/24** | Review XII CPU correctness fixes | Implemented in `069126a1d`: AArch64 `preserve_none` convention/register map and trampoline return handling, instruction-cache publication barriers, PPU far-jump return fix, Giga-mode real-function disablement on ARM64, register-offset MMIO decode, and `AArch64JIT` in `PPU_TRANSLATOR_FP`. Unit/static coverage is in the suite; runtime crash-matrix validation remains. | Validate on the #16484 title list (including #20216 and #19936) with empty and warm caches; keep the C0 tests in CI. |
| **XII-22** | LLVM SPU spill failure | Open, upstream-dependent (`Cannot scavenge register`, #19801); the retry without `TBL2`/`TBX2` remains. | Reproduce on a failing block's IR with `llc`; do not block the release on a local workaround. |
| **XII-23** | 128-byte padding correction | Measured on M5 Pro: 64-byte spacing showed no false sharing; the existing 128-byte reservation stride is harmless but not a measured win. M1–M4 and A18 Pro were not tested. | Do not extend padding without measurement on that chip; keep the current stride. |

---

## 6. Release engineering and CI

| Item | Evidence | What remains |
|---|---|---|
| **Single MAP_JIT region and JIT entitlements** | `Utilities/jit_region.{h,cpp}` now owns the process-wide reservation; `JITASM.cpp` and each LLVM module reserve/release blocks through it, and `JITLLVM.cpp` publishes code with the cache barrier. `rpcs3/rpcs3.entitlements` grants `allow-jit`, `allow-unsigned-executable-memory` and `disable-library-validation`; `.ci/deploy-mac.sh` and `.ci/deploy-mac-homebrew.sh` sign with it. `rpcs3/util/vm_native.cpp` commits mixed published/reserved wx ranges one VM region at a time so macOS 26 does not reject a repeated RWX `mprotect`. | Confirm the signed bundle launches and JITs on macOS 26 (requires explicit user launch approval), including the hardened-runtime single-region rule (Review XII C7-1). Add a signed-bundle smoke check once CI signing exists. |
| **Signing / notarisation / symbols / crash reporting** | Ad-hoc signing now supplies the JIT entitlements, but there is still no notarisation/stapler, dSYM/symbol upload, or crash reporting policy in `.github/workflows` or `.ci`. (`metal4-release.yml` exists; `rpcs3.yml` runs validation layer.) | Add notarisation/stapling with hardened runtime and symbol/dSYM upload; decide crash-reporting policy before a public default. |
| **G-18 validation CI** | `.github/workflows/rpcs3.yml:127-134` sets `MTL_DEBUG_LAYER=1` and `MTL_SHADER_VALIDATION=1`; device lifecycle/allocation tests create a real device and commit a queue, but a headless capture replay remains the next step. | Add the device-creating harness/capture-replay step so the validation layer covers real draw/store-action paths, not only lifecycle tests. |
| **CI scrubbed-tree build** | REVIEW XI §6 recommends building/unit-testing the scrubbed tree on every push to `metal4-dev`, not only at release cuts. | Wire the scrubber-verified build/test job into CI on the dev branch. |
| **Runtime validation matrix** | Static/unit work is complete for Review XII; the remaining proof is on-device: signed-bundle launch, snapshot-stream race checks, tier-two pipeline and snapshot stability, fullscreen recovery, MetalFX resize, Game Mode, and the CPU title matrix. | Run the §7 matrix with explicit approval for app launches; do not treat unit tests as device confirmation. |

---

## 7. Runtime-only measurements and experiments

These cannot be closed by static code work alone; they need a dev build and,
where the app must launch, explicit user authorization.

| Item | Why it matters / evidence | Next run |
|---|---|---|
| **Demon's Souls strobe probes** | `DS-STROBE-INVESTIGATION.md` §0.1 still says “Not yet” for the three symptoms: floor/water flash white, whole frames black/grey (85-99% black) or 92-94% white, and sharpness split (only right half sharp, seam at x=640). Probes are implemented but never run: `MTL_PROBE_VARIANT=serialise` (one command per encoder, wait-idle per draw), then `sentinel`/`poison`. Review XII says to re-test after XII-1/XII-2/XII-4, since those are timing-dependent content-corruption fixes, before treating the probes as the only explanation. | Run on a dev build with user authorization; `serialise` separates missing GPU ordering from content bugs, then `sentinel`/`poison` name the never-painted surface. Root cause remains unknown until run. |
| **A18 Pro / Neo re-measure** | No A18 Pro run since 2026-12-06 stall fixes; 30 fps target through the exposure scene unconfirmed. REVIEW XI X-9/X-10 frame time, memory, thermal rows pending. | Re-run the Demon's Souls route on the Neo with a dev build, capture frame-time/memory/thermal and mode timings; compare against the 2026-12-06 baseline. |
| **Review XII device validation** | Unit/static coverage is green (879 tests), but the race and visual paths need a device: signed-bundle launch/JIT on macOS 26, stream-snapshot and surface-load race screenshots, tier-two pipeline stutter/shutdown, fullscreen `toggleFullScreen:` recovery, MetalFX resize stability, and Game Mode activation. | Run with explicit launch approval; capture logs/screenshots and record pass/fail per item without treating unit tests as device confirmation. |
| **L30 semaphore spin** | Measured 1,259 ms over 10 s (12.6% wall), ~190k wait entries/frame; commit `266a0f763` kept the wait hook on its no-work fast path, but the post-fix cost is unmeasured. | Re-measure wait entries/time; if still hot, coalesce label commits or reduce wake overhead (REVIEW XI §5 P-4/P-8). |
| **L31 refused compose** | 10.1% of flips had the compositor refuse the frame and present a clear (`present/compose refused` = 383/3803). | Re-measure; fix the present-source/clear path if it remains. |
| **PF performance residuals** | PF-8 present snapshot copy on every flip (`MTLPresentFrame.cpp:700-811`), plus PF-1/2/3/6/7/12 re-measure/rank items from REVIEW XI §12.3. Most are runtime-measured, not statically closable. | After the re-measure, rank P-1..P-7 and the old PF rows; implement only measured wins. |
| **ST-6 16K-page ZCULL tracing** | See §1; issue #19610; requires tracing the self-fault every frame. | Add/use the trace probe on device, identify the faulting access, then remove the in-place flush workaround. |
| **CPU-19 measurement protocol** | See §5; requires the two-machine/three-title run matrix and Instruments/powermetrics capture. | Run the protocol and archive results. |
| **CPU-14 Game Mode confirmation** | See §5. | Confirm the menu-bar Game Mode indicator in native fullscreen. |
| **Intel capture** | Listed in REVIEW XI §12 as pending runtime evidence. | Capture/compare on an Intel host if one is available; otherwise record as out of Apple-silicon scope. |
| **e11/e13 experiment results** | `docs/research/metal4/experiments/exp_probe.mm` and `EXPERIMENTS-REVIEW-VIII-RESULTS.md` are committed (T-19 done), but the e11/e13 results remain unusable per the results doc. | Re-run e11/e13 only if their question still gates a decision; do not cite the unusable results. |
| **L111 probe ambiguity** | Closed as docs-only limitation: the colour patch probe reads colour bytes only, so forced-output (`MTL_PROBE_FORCE_FP`) is the supported way to separate execution from output. | No further work. |

---

## 8. Verified fixed / stale rows (do not re-open)

This section records findings that a later commit already closed. It is here so
that older review rows are not re-filed as open work.

### Review XII
- **XII-1..XII-16** implemented/tested in `069126a1d` and the follow-up
  snapshot/page-protection passes (`f7bd932c6`, `d8d6fd14e`), except the
  device-only race and visual checks in §7. Details:
  - **XII-1** zero-copy vertex views removed; the default path copies into the
    ring and the promoted stream-snapshot cache (probe-gated) copies once per
    content version, invalidates on host writes/unmap, releases holds through
    the shared page table, and reports copies/evictions/demotions.
  - **XII-2** surface loads snapshot guest bytes with a CPU `memcpy` into a
    staging allocation at record time before the GPU copy/decode, so a guest
    rewrite before commit cannot change the texture.
  - **XII-3** default-NaN scope now leaves `VNMSUBFP` with the positive default
    NaN; `PpuDefaultNan.TranslatedVnmsubfpKeepsPositiveDefaultNan` covers it.
  - **XII-4** page protection is released through the shared table with
    preserve/neighbour holds; texture, ZCULL and prelocked blit ranges share the
    owner. `TextureProtection.*` covers the shrink/no-access/hybrid cases.
  - **XII-5** macOS fullscreen requests route through `toggleFullScreen:`, the
    observer reports actual state, and pending requests recover instead of
    sticking.
  - **XII-6** interpreter pipelines enter the pipeline archive; **XII-7** adds
    the tier-two flexible-pipeline cache, retry/cap, priority queue and clean
    shutdown; **XII-8** drives hold duration from measured flip cadence;
    **XII-9** leaves vsync-off uncapped.
  - **XII-10..XII-16** cover fault-severity latching, page-policy decay/reset,
    index-conversion validation, MetalFX extent stability/cache bound, workaround
    cleanup, legacy config migration and pacing-comment cleanup.
- **XII-17..XII-21 and XII-24** implemented in `069126a1d`: AArch64
  `preserve_none` convention/register map and trampoline returns, JIT
  instruction-cache publication barriers, PPU far-jump returns, Giga real-function
  disablement, register-offset MMIO decode, and `AArch64JIT` in
  `PPU_TRANSLATOR_FP`. **XII-22** remains upstream-dependent (see §1);
  **XII-23** is a measurement correction, not a code change: the existing
  128-byte stride stays but does not justify extending padding without testing.
- **Same-pass follow-ups (not new Review XII ids):** `rpcs3/util/vm_native.cpp`
  commits mixed published/reserved wx ranges one VM region at a time so macOS 26
  does not reject a repeated RWX `mprotect` (`JitRegion.*`); the flexible
  pipeline cache is shut down before program teardown and its tier-two closures
  share `pipeline_job_ref_owner`, fixing the destructor assertion
  (`MTLFlexiblePipelineCache.ShutdownDropsQueuedBuildsAndRejectsMore`).

### Review XI and X
- **XI-1..XI-13** implemented (topology/MFC cache, present-recorder drop ledger,
  SPU concurrency bound, PPU stop, macOS fullscreen, feedback overflow, ZCULL
  `query_ready`, ledger bands, ring shrink ordering, clip-distance wording,
  `valid_plane`, fault-frame wording). **XI-5 (`VNMSUBFP`) was not actually
  fixed until XII-3** (`069126a1d`); XI-11 clip tooltip at `tooltips.h:59`; XI-9
  ledger bands; XI-10 `release_idle`; XI-12 `valid_plane`; XI-6 fullscreen is
  completed by XII-5.
- **X-1..X-23** addressed, including X-3 external tickets, X-7 fingerprint,
  X-14 gated `note_invalidated`, X-20 diagnostics gate, X-21 unsynchronised drop.

### Review IX / VIII
- Review IX S-1 flexible pipelines and S-4 present pacer are now complete beyond
  their first pass: XII-7 adds the tier-two build/retry/shutdown path and XII-8
  replaces the vblank-rate target with measured flip cadence. S-3 MetalFX (plus
  XII-13 resize/cache bounds), P-5 stale doc deleted, and L30 semaphore fast path
  landed (`266a0f763`).
- B-1..B-14, D-1..D-11, P-1..P-5 closed (including B-13 hard cap +
  `can_allocate`, B-14 `drop_msl_source`, D-4 readback epoch checks, D-9 flush
  union, G-5 device-loss recreation).
- **Q-1** per-frame guest-fault counter now exists
  (`Utilities/Thread.cpp:110-115,1611`; consumed at `MTLPresentFrame.cpp:1673`).
- **Q-5** clip tooltip corrected (`tooltips.h:60`), no code change.
- **Q-6** present queue checked, separate present queue already exists, no action.
- **Q-7** 4 KB-page mode is blocked for upstream-style distribution (ad-hoc
  signing/no paid team; SIGKILL tested), not an open implementation item.
- **Q-2** is doc-only evidence links in REVIEW VIII prose; include in a doc
  refresh if desired.

### Review VII / memory / older docs
- **H-13** implementation-heavy header: `MTLTextureCache.h` takes only declarations; the four
  `generate_*` paths share `generate_from_images` in `MTLTextureCache.cpp` (`70b08b94d`).
- **H-16** formatting: Metal-local `.clang-format` inherits the parent config with
  `ColumnLimit: 140` and all Metal sources were formatted in their own commit (`7024e9034`).
- **H-5** shared RSX hooks audited: `on_fifo_desync`, `RSXProgramWriteWatch`/`getenv` and the
  HLE-channel probe are dev-only and excised in release; `set_guest_memory_mapped_handler` is a
  generic production backend interface; the program-key FNV already runs word-wise
  (`50940a7e1`). No release-visible shared hook remains.
- **H-12** mutable globals audited: the remaining process-wide state is limited to diagnostics
  (`g_recorder_registry` in an excised range), the process-wide abandoned-worker guard, the
  stats singleton and the published layer state; their process-wide lifetime is documented in
  the declarations (`70b08b94d`). No risky object migration was taken.
- **H-15** workaround table and dev-only disable mask landed with S-11 (`af5b99e26`); **H-4**
  remains a documented deferral in §1.
- **SY6** dedicated heap retirement (`CoalescesFreedSpansAndRetiresDedicatedHeaps`);
  **SY10** fixed (`MTLFramebuffer.cpp:416-483`, `MTLSurface.cpp:1365-1402`);
  **TX5/TX10/TX11**, **L128**, **PF8** (nil-drawable parity row), **N-9**,
  **N-13**, **H-2**, **C-9**, **C-12**, **C-17**, **C-18**, **C-36** verified
  fixed.
- **M-2** pressure source `DISPATCH_SOURCE_TYPE_MEMORYPRESSURE`
  (`MTLDevice.cpp:59-75,602-613`) and live-span pressure bands
  (`MTLPresentFrame.cpp:950-1060`); **M-4** present-only profile
  (`MTLGSRender.cpp:568-602`, `MTLConstants.cpp:231-270`,
  `MTLResourceManager.cpp:667-685`); **M-5** temporary pool trimmed by bytes and
  entries (`MTLTextureCache.cpp:1387`, `MTLTextureCache.h:1311,1326`); **M-8**
  guest window reduced to 256 MB local import with before/after allocation
  logging/accounting (`MTLDevice.cpp:1255-1315`).
- **M-11(c), M-12, M-14, M-19** mitigations verified: published layer
  width/height packed into one atomic (`MTLMetalLayer.mm:127,327`); depth
  bounds reads stored depth (`MTLFragmentProgram.cpp:681-698`,
  `DepthBoundsReadsTheStoredDepth` test); archive generation rotation landed
  (`e5542524d`); raw compile-job pointers remain behind the documented assert
  option.
- **REVIEW VII N-items** N-1..N-17 and H-14/H-17 fixes landed through
  `5222d4a07` except the open residual items listed above.
- **CPU-3/5/8/11/13/14/15/18** verified (CPU-18 doc correction in
  `fee6ab00e`; CPU-14 only runtime confirmation remains). Review XII's CPU
  additions XII-17..XII-21 and XII-24 are fixed in `069126a1d`; XII-22 and
  XII-23 are recorded in §1/§5.
- Older FINAL/PART2/PART3 items are largely folded into REVIEW VII/VIII/IX;
  spot checks found the previously open M-4/M-5/M-8/M-11/M-12/M-14 fixed or
  mitigated, `die()` removed from Metal files, and resolve pipelines using
  `m_task_options` (`MTLCommandRecorder.cpp:1276`). Un-restated residuals are the
  Q-3/Q-4 audits, CPU-16/17/19 items and the runtime experiments above.

### Reviews and docs still requiring an audit/doc pass
- **Q-3:** general audit of generated MSL for uninitialised private arrays is not
  done (interpreter register files are zeroed at `e40622e29`).
- **Q-4:** FB25499479 shift-miscompile audit of generated MSL has no artifact.
- **Q-2:** add the KosmicKrisp #16924 / Mesa #16686 evidence links to the B-2/B-3
  prose/upstream PR description if the review docs are retained.
- **`METAL4-TODO.md` / `DESIGN-REMAINING.md`:** refreshed 2026-12-29 for
  Review XII with status banners, landed/deferred evidence and updated test
  counts; no longer stale. `CPU-NATIVE-REVIEW.md` carries the XII-23/§3.2/§3.3
  corrections in §5 above and in its own status notes.

---

## 9. Suggested order

1. Validate the **signed/entitled bundle** on macOS 26 with explicit user launch
   approval, including the shared `MAP_JIT` reservation and the JIT `mprotect`
   path; then run the **Demon's Souls strobe probes** (or retest after
   XII-1/XII-2/XII-4 before probing) to root-cause the visual defects.
2. Re-measure the **A18 Pro / Neo** route (frame time/memory/thermal), then
   **L30/L31** and the **PF residuals**; verify the device-visible Review XII
   items (snapshot streams, surface snapshots, fullscreen recovery, MetalFX
   resize, tier-two pipeline behavior).
3. Run the **CPU-19 protocol** and the #16484 crash matrix for XII-17..XII-21;
   resolve **CPU-16/17** decisions and confirm **CPU-14** Game Mode on device.
   Address **ST-6** self-fault tracing.
4. Land the remaining test harnesses listed in §2 (including T-13/T-14 and the
   replay basis for deferred design work); keep **H-4** deferred until that
   safety net and device runs are available.
5. Release engineering: notarisation with hardened runtime, symbols, crash
   reporting, scrubbed-tree CI and the G-18 device/capture CI step before any
   public default.

Landed since the previous snapshot: Review XII GPU and CPU fixes (XII-1..XII-21,
XII-24), Review IX S-1/S-4 completion via XII-7/XII-8, settings
S-4/S-6–S-11 rows, H-5/H-12/H-13/H-15/H-16 code-health rows, the
PF-18/S-2/S-5/S-7/S-8 decisions in §3, the JIT entitlement/single-region work,
and the refresh of `METAL4-TODO.md` / `DESIGN-REMAINING.md`.

---

## 10. Untracked work note

`rpcs3/tests/test_ppu_partial_store.cpp` is present but untracked in this
checkout (Review XII saw a checkout without it) and is not in
`rpcs3/CMakeLists.txt`. Do not sweep it into unrelated commits; it is the
uncommitted STVLX/STVRX test for **CPU-17 / T-H3** and should be landed by its
owner with the corresponding translator change and CMake entry.
