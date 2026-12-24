# METAL4-OPEN-TODO — consolidated open items

**Baseline:** `metal4-dev` at `5222d4a07` (2026-12-22), plus the untracked
`rpcs3/tests/test_ppu_partial_store.cpp` noted below. Refreshed 2026-12-24
after the code-health and design-decision pass; the suite is green at 824
passed, 1 disabled.

**Sources audited:** all documents in `docs/research/review/`
(`METAL4-BACKEND-REVIEW.md`, `-PART2`, `-PART3`, `-FINAL`, `-VI`, `-VII`,
`-VIII`, `-IX`, `-X`, `-XI`, `CPU-NATIVE-REVIEW.md`,
`APPLE-SILICON-REARCHITECTURE.md`), the design notes
(`METAL4-TODO.md`, `DESIGN-REMAINING.md`, `DS-STROBE-INVESTIGATION.md`) and the
experiment results under `docs/research/metal4/experiments/`.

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

The remaining code-defect and code-health rows from the previous snapshot have
landed, been closed with a recorded decision, or been audited; see §8. The two
rows above are the only open/deferred code items: ST-6 is runtime-blocked and
H-4 is a documented deferral.

---

## 2. Tests to add or wire

| ID | Test | Evidence | What remains |
|---|---|---|---|
| **T-H3a/T-H3b** | STVLX/STVRX byte-exactness and race tests | `rpcs3/tests/test_ppu_partial_store.cpp` exists **untracked** in the working tree and is not listed in `rpcs3/CMakeLists.txt`. Translator implementation exists at `PPUTranslator.cpp:4020,4063`. | Land the test through its owner, add it to CMake, and keep it out of unrelated commits until then. It cannot build/run in CI while untracked/unlisted. |
| **T-3** | Flush queue under contention | No matching test found. REVIEW VII §9 describes N guest threads in `producer_wait`, simulated loss, all return (ST-4). | Add unit test covering contention, loss and all-return paths. |
| **T-6** | `stream_ring` forced grow bumps generation | No matching unit test found (C-3). | Add the test asserting generation bump on forced growth. |
| **T-11** | 3D/cube/mip copy-region span arithmetic | `MTLTextureCache.cpp:219-261` arithmetic not factored into a pure function; no table test found. | Factor span maths and table-test `bytesPerImage == row_pitch * image_rows` across 3D/cube/mip shapes. |
| **T-13** | Full GPU upload → sample → readback harness | Only `test_rsx_metal4_device_lifecycle.cpp:208,252` (`DeviceQueueAndEmptyCommitSmoke`) exists; no full harness. | Build one device-backed test binary reused for packed formats, view retirement, readback clamp, dual-timeline fake event, sampler fields and heap-count stat. |
| **T-14** | Golden-image cross-backend diff | No golden references/replay test found. | Headless capture replay rendering N frames on Metal and Vulkan (MoltenVK or KosmicKrisp); compare present source per channel with a tolerance mask; store references under `rpcs3/tests/data/rsx/`; run on the macOS runner. |
| **T-16** | Capture hotkey and per-draw debug groups | Only `pushDebugGroup("RSX pass")` exists (`MTLCommandRecorder.cpp:4472`); no per-draw clause groups or capture hotkey. | Add the `gs_frame` key to arm next-frame capture and per-draw clause debug groups under `MTL_DEBUG_LOGS` using a static label table. |
| **T-17** | AOT `.mtl4-json` pipeline export | Absent. | Add the debug action that walks `program_cache` and writes each `MTL4RenderPipelineDescriptor` as `.mtl4-json` for offline `metal-tt` archives. |
| **T-18** | Shared `gcm_format_desc.h` | Absent. | Add the shared format description `{gcm, bpe, swap_width, guest_argb_bits}` and have backends supply `{host_format, swizzle}`; round-trip test derives swizzle. |
| **T-H4** | IBTC / exec-table patch test | No test; IBTC is not merged. | Only relevant if IBTC is merged; check counter first and add patch test with the merge. |
| **T-4 / T-5 partial** | Pipeline jobs / heap coalescing and ring concurrency | `pipeline_jobs` is covered at `test_rsx_metal4_state.cpp:2688`; heap coalescing/retire at `test_rsx_metal4_device_lifecycle.cpp:330`. Ring cap/rounding concurrency coverage is incomplete. | Add the missing ring cap/rounding concurrency cases; verify the existing tests still cover the latest state. |

**Already covered (do not duplicate):** T-1, T-B2, T-B4, T-B5, T-B7, T-B9,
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
| **Stale design docs** | `DESIGN-REMAINING.md`, `METAL4-TODO.md` | Refreshed 2026-12-24: both now carry a status banner, landed clusters/rows are marked with current evidence, runtime-only rows retain their `needs run` markers, and F9/ST-6/H-4 remain honestly open or deferred. | No further work in this pass. Keep them as design/evidence references; use this file as the live checklist. |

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
S-10 (MetalFX spatial scaling, `MTLUpscaleMetalFX.{h,cpp}`,
`emu_settings.cpp:1136`). **S-4** (legacy fast-math toggle) was closed by
deleting the toggle in favour of the shader precision/math path (`1195a37a7`).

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
| **CPU-3/5/8/11/13** | CPU-native/wait fixes | Verified done: `switch_thread()` yield (`SPUThread.cpp:57-60`), subpage map, FPCR.DN/default-NaN (`util/simd.hpp:565-630`), Apple affinity skip. | Do not re-open; keep coverage in the replay/CPU tests. |

---

## 6. Release engineering and CI

| Item | Evidence | What remains |
|---|---|---|
| **Signing / notarisation / symbols / crash reporting** | `.ci/deploy-mac.sh` only does `codesign --deep -fs - RPCS3.app`; no notarisation, stapler, dSYM/symbol upload, or crash reporting found in `.github/workflows` or `.ci`. (`metal4-release.yml` exists; `rpcs3.yml` runs validation layer.) | Add notarisation/stapling and symbol/dSYM upload; decide crash-reporting policy before a public default. |
| **G-18 validation CI** | `.github/workflows/rpcs3.yml:127-134` sets `MTL_DEBUG_LAYER=1` and `MTL_SHADER_VALIDATION=1`; device lifecycle/allocation tests create a real device and commit a queue, but the comment says a headless capture replay remains the next step. | Add the device-creating harness/capture-replay step so the validation layer covers real draw/store-action paths, not only lifecycle tests. |
| **CI scrubbed-tree build** | REVIEW XI §6 recommends building/unit-testing the scrubbed tree on every push to `metal4-dev`, not only at release cuts. | Wire the scrubber-verified build/test job into CI on the dev branch. |

---

## 7. Runtime-only measurements and experiments

These cannot be closed by static code work alone; they need a dev build and,
where the app must launch, explicit user authorization.

| Item | Why it matters / evidence | Next run |
|---|---|---|
| **Demon's Souls strobe probes** | `DS-STROBE-INVESTIGATION.md` §0.1 still says “Not yet” for the three symptoms: floor/water flash white, whole frames black/grey (85-99% black) or 92-94% white, and sharpness split (only right half sharp, seam at x=640). Probes are implemented but never run: `MTL_PROBE_VARIANT=serialise` (one command per encoder, wait-idle per draw), then `sentinel`/`poison`. | Run on a dev build with user authorization; `serialise` separates missing GPU ordering from content bugs, then `sentinel`/`poison` name the never-painted surface. Root cause remains unknown until run. |
| **A18 Pro / Neo re-measure** | No A18 Pro run since 2026-12-06 stall fixes; 30 fps target through the exposure scene unconfirmed. REVIEW XI X-9/X-10 frame time, memory, thermal rows pending. | Re-run the Demon's Souls route on the Neo with a dev build, capture frame-time/memory/thermal and mode timings; compare against the 2026-12-06 baseline. |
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

### Review XI and X
- **XI-1..XI-13** implemented (topology/MFC cache, present-recorder drop ledger,
  SPU concurrency bound, PPU stop, VNMSUBFP default-NaN, macOS fullscreen,
  feedback overflow, ZCULL `query_ready`, ledger bands, ring shrink ordering,
  clip-distance wording, `valid_plane`, fault-frame wording). XI-11 clip tooltip
  at `tooltips.h:59`; XI-9 ledger bands; XI-10 `release_idle`; XI-12
  `valid_plane`.
- **X-1..X-23** addressed, including X-3 external tickets, X-7 fingerprint,
  X-14 gated `note_invalidated`, X-20 diagnostics gate, X-21 unsynchronised drop.

### Review IX / VIII
- S-1 flexible pipelines, S-3 MetalFX, S-4 present pacer, P-5 stale doc deleted,
  L30 semaphore fast path landed (`266a0f763`).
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
  `fee6ab00e`; CPU-14 only runtime confirmation remains).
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
- **`METAL4-TODO.md` / `DESIGN-REMAINING.md`:** refreshed 2026-12-24 with status
  banners and landed/deferred evidence; no longer stale.

---

## 9. Suggested order

1. Run the **Demon's Souls strobe probes** on a dev build (needs user launch
   approval); root-cause the visual defects before tuning performance.
2. Re-measure the **A18 Pro / Neo** route (frame time/memory/thermal), then
   **L30/L31** and the **PF residuals**.
3. Address the **ST-6** self-fault tracing, **CPU-16/17/19** decisions/process,
   and the **G-18** device/capture CI harness.
4. Land the remaining test harnesses listed in §2 (including T-13/T-14 and the
   replay basis for deferred design work); keep **H-4** deferred until that
   safety net and device runs are available.
5. Release engineering: notarisation, symbols, crash reporting and scrubbed-tree
   CI before any public default.

Completed in this pass: S-4/S-6–S-11 settings/UX rows, H-5/H-12/H-13/H-15/H-16
code-health rows, the PF-18/S-2/S-5/S-7/S-8 decisions in §3, and the refresh of
`METAL4-TODO.md` / `DESIGN-REMAINING.md`.

---

## 10. Untracked work note

`rpcs3/tests/test_ppu_partial_store.cpp` is present but untracked at this
baseline and is not in `rpcs3/CMakeLists.txt`. Do not sweep it into unrelated
commits; it is the uncommitted STVLX/STVRX test for **CPU-17 / T-H3** and should
be landed by its owner with the corresponding translator change and CMake entry.
