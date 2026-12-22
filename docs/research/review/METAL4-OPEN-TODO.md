# METAL4-OPEN-TODO — consolidated open items

**Baseline:** `metal4-dev` at `5222d4a07` (2026-12-22), plus the untracked
`rpcs3/tests/test_ppu_partial_store.cpp` noted below.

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
| **C-8 residual** | Depth compare / bounds mirror | `MTLDrawPrepare.cpp:2465-2531`: direct path fixed at `:2515-2531`; mirror path only assigns `frame.depth_input` when `mirror._impl` is non-null. No fallback when `mirror_depth()` returns empty. `MTLArgumentBinds.cpp:149,221-230` treats an unbound depth-input slot as zero. | If the mirror cannot be made/opened, the draw must not keep the emulated depth-compare/depth-bounds shader variant with slot 50 unbound. Drop the draw or clear the compare/bounds control bits so the emitted shader matches the state. Add a regression test for mirror creation/encoder failure. |
| **Non-Apple build break** | `settings_dialog.cpp` | `rpcs3/rpcs3qt/settings_dialog.cpp:1549` calls `ui->metalCaptureGroup->setVisible(false)` inside `#ifndef __APPLE__`, but `metalCaptureGroup` no longer exists anywhere in the `.ui` file (only reference in the repo). | Remove the stale line together with the deleted capture group. Build at least one non-Apple/dialog target or run the UI compile check that would catch it. |
| **ST-6 / MTLSync self-fault workaround** | ZCULL/protected-page sync | `rpcs3/Emu/RSX/MTL/MTLSync.cpp:436-441` still documents that the RSX thread faults on its own protected page every frame; the flush runs in place because waiting stalls the run (known 16K-page ZCULL issue, upstream #19610). | Identify the faulting access with a 16K-page trace/device run, then remove the workaround by fixing the owning range/access. Runtime tracing required. |
| **S-4 legacy fast math** | Settings / shader compile | `disable_msl_fast_math` still exists in `rpcs3/Emu/system_config.h:186`, `settings_dialog.ui` (`disableMslFastMath`), and `MTLDevice.cpp:79-82` forces `Safe` when set. | Decide whether to delete the legacy checkbox in favour of Math Mode (as REVIEW VII requested) or keep it as a documented compatibility alias. Currently a policy decision, not a runtime bug. |
| **L111 colour probe ambiguity** | Diagnostics only | `docs/research/metal4/design/METAL4-TODO.md:389`: the dev colour probe cannot distinguish “the fragment wrote zero” from “no fragment ran” on a zero target. `MTL_PROBE_FORCE_FP` is the existing manual workaround. | Make the probe distinguish execution from output (e.g. write a non-zero marker in a separate channel/attachment) or document the limitation permanently. Dev-only; excised from release. |
| **H-4 giant functions/files** | Code health | `MTLCommandRecorder.cpp` ~6290 lines, `MTLDrawEmit.cpp` ~3679, `MTLDrawPrepare.cpp` ~3229, `MTLGSRender.cpp` ~2818, `MTLPresentFrame.cpp` ~2290, plus `end_draw`/`emit_geometry`/`present_frame` remaining large. | Continue the stage-based split (`end_draw`, `emit_geometry`, `present_frame` — REVIEW IX P-6) and move diagnostics into their own file behind stage hooks. Refactor only with tests green. |
| **H-5 shared RSX hooks** | Shared code / upstreamability | Shared-code hooks remain: `MTLGSRender::on_fifo_desync` at `MTLGSRender.cpp:2533`; `set_guest_memory_mapped_handler` on `rsx::thread` (`RSXThread.h:462-465`); `MTLDevice.cpp:557` `TODO(revert)` HLE-channel probe; `RSXProgramWriteWatch` `getenv`; 128-bit key byte-wise FNV still runs for every backend (N-9). | Revert or upstream each hook separately and keep shared changes to interfaces VK/GL can use. Audit the remaining diff outside `Emu/RSX/MTL`. |
| **H-12 mutable globals** | Code health | `g_recorder_registry`/`g_recorder_registry_lock` (`MTLCommandRecorder.cpp:163-185,2540`), `g_abandoned_workers` (`MTLDevice.cpp:57`, `MTLDevice.h:94`), `stats::get()`, the watchdog thread and hot-path function-local statics remain. The old `g_guest_mapping_mutex`/owner globals were already removed (N-8). | Move the remaining mutable state into the renderer/device objects; keep only process-wide diagnostic registries where unavoidable and document lifetime. |
| **H-13 implementation-heavy header** | Code health | `MTLTextureCache.h` is ~1387 lines; the four `generate_*` methods (`generate_cubemap_from_images`, `generate_3d_from_2d_images`, `generate_atlas_from_images`, `generate_2d_mipmaps_from_images`) remain inline at `:793-885` with duplicated clear logic. | Move bodies to `MTLTextureCache.cpp` and factor the shared clear block. |
| **H-15 no workaround table** | Code health / settings | No `MTLWorkarounds.h` and no `metal_disable_workarounds` setting/code found under `Emu/RSX/MTL/`. Scattered workarounds remain (depth bounds disabled after a trap, BGRA8 fallback, `PixelFormatView` on depth, relaxed math, 2-byte index offset). | Add the workaround enum/predicate/FB number table and dev-only disable bitmask as planned, or document each surviving workaround in one place. Cross-reference S-11. |
| **H-16 formatting** | Tooling | Root `.clang-format` has `ColumnLimit: 0`; no `rpcs3/Emu/RSX/MTL/.clang-format`; long lines (200+) exist in Metal sources. | Add the Metal-local `.clang-format` (`BasedOnStyle: InheritParentConfig`, `ColumnLimit: 140`) and run it on Metal files only, without mixing formatting into unrelated commits. |
| **PF-18 render graph decision** | Design decision | REVIEW VII PF-18 remains undecided: pass merging / declaring a whole frame before encoding is not implemented. Store actions are compiled at close and memoryless transients work; whole-frame graph is not. | Make and record the decision (defer behind per-pass fixes, or pursue behind a dev flag with `pass_restarts`/store-byte stats). Keep it separate from the already-landed store-plan work. |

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

## 3. Design workstreams not started

| ID | Workstream | Evidence / state | Next step |
|---|---|---|---|
| **REVIEW IX S-2 / MS-2** | Pass merging, tile shaders and imageblocks | No `MTL4TileRenderPipeline` or `imageblock` code found. Only memoryless transients exist from the store-plan work. | Design/measure pass merging and programmable blending/tile memory as a follow-up to the PF-18 decision. |
| **REVIEW IX S-5 / MS-6** | Replay-based regression harness | No end-to-end capture replay test; only unit scheduler/ref tests. | Build replay CI on top of T-13/T-14; this is the safety net for later structural changes. |
| **REVIEW IX S-7 / MS-3** | Direct shader emission | Bounded interpreter and S-1 flexible pipelines are present; direct emission not started. | Keep interpreter as baseline; evaluate direct MSL emission only after the replay harness and measurements. |
| **REVIEW IX S-8** | Indirect command buffers for repeated draw streams | No `MTLIndirectCommandBuffer` usage found. Optional. | Treat as an experiment after S-2/replay; only for stable-key draw sequences. |
| **PF-18** | Whole-frame render graph | Not started; see §1. | Decide and record (see §1). |
| **Stale design docs** | `DESIGN-REMAINING.md`, `METAL4-TODO.md` | `DESIGN-REMAINING.md` still describes open clusters (S7/S4, masked fills, depth read-back, index promotion, sync hardening, output/present recovery, performance). `METAL4-TODO.md` status rows are stale: FSR (F3), RCAS (F2), draw batching (DR10), high-precision Z (F9) have code; several “open” rows are verified fixed (SY6, SY10, TX5, TX10, TX11, L128, PF8). | Refresh both against this HEAD before using their row states for planning; keep them as evidence/design references rather than the live checklist. |

---

## 4. Settings and UX gaps (REVIEW VII §7)

| ID | Gap | Evidence | What remains |
|---|---|---|---|
| **S-6** | Invariance and Pipeline Archive are user-visible on Apple | Only hidden under `#ifndef __APPLE__` in `settings_dialog.cpp:1542-1549`; not gated behind developer mode. | Move to dev-only settings; pair with S-9 cache clear. |
| **S-7** | Metal Diagnostics Overlay is a separate setting | `metal_diagnostics` in `system_config.h:202`, `settings_dialog.cpp:1535`; overlay code at `MTLPresentFrame.cpp:1660,1767,1786`. | Fold into the performance overlay detail level instead of a separate checkbox. |
| **S-8** | Memory budget is separate from VRAM allocation limit | `metal_memory_budget_mb` is still its own spinbox (only hidden on non-Apple), not merged with the VRAM allocation limit. | Merge into the unified memory limit or document why Metal needs a distinct control. |
| **S-9** | No “Clear Metal cache” action | Game-list only has generic `RemoveShaderCache` at `game_list_actions.cpp:1240-1270`, matching `shaders_cache`, not Metal archive/title cache directories. | Add the Metal cache-clear action for `shaders_cache/metal/archive-*` and the title's Metal shader cache. |
| **S-11** | Missing dev-only settings | No dev-only controls for interpreter step limit (compile-time 4096 in `MTLDrawStages.h:114-149`), present layer opaque, disable-workarounds bitmask, upload-ring cap/pre-size. | Add dev-only settings matching the existing dev-settings pattern, default-off in release. |
| **S-5 capture leftover** | `metalCaptureGroup` compile break | Capture is implemented through `RPCS3_MTL_CAPTURE`/RenderDoc (`MTLStats.cpp:31,56`) and excised (`EXCISE-BEGIN mtl-gpu-capture`, `MTLStats.cpp:17-134`), but the stale `settings_dialog.cpp:1549` reference breaks non-Apple builds. | See the code-defect row in §1. |

**Closed settings (do not re-open):** S-1 (Hardware ColorSpace Remapping),
S-2 (Force High Precision Z greyed under Metal with tooltip,
`settings_dialog.cpp:892-922`), S-3 (RenderDoc Compatibility mapped to capture),
S-10 (MetalFX spatial scaling, `MTLUpscaleMetalFX.{h,cpp}`,
`emu_settings.cpp:1136`). **S-4** is tracked in §1 as a policy decision.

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
| **L111 probe ambiguity** | Dev-only diagnostic limitation; see §1. | Improve or close as documentation only. |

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
- **`METAL4-TODO.md` / `DESIGN-REMAINING.md`:** stale status rows and design
  clusters; refresh as described in §3.

---

## 9. Suggested order

1. Fix the two small code defects: **C-8 residual** and the non-Apple
   **`metalCaptureGroup`** compile break; add the missing test coverage where
   cheap (mirror failure, non-Apple UI compile).
2. Run the **Demon's Souls strobe probes** on a dev build (needs user launch
   approval); root-cause the visual defects before tuning performance.
3. Re-measure the **A18 Pro / Neo** route (frame time/memory/thermal), then
   **L30/L31** and the **PF residuals**.
4. Address the **ST-6** self-fault tracing, **CPU-16/17/19** decisions/process,
   and the **G-18** device/capture CI harness.
5. Close settings/UX work (**S-6/S-7/S-8/S-9/S-11**) and code health (**H-4/H-5/
   H-12/H-13/H-15/H-16**), then refresh the stale design/TODO docs and land the
   **T-3/T-6/T-11/T-13/T-14/T-16/T-17/T-18** tests/harnesses.
6. Release engineering: notarisation, symbols, crash reporting and scrubbed-tree
   CI before any public default.

---

## 10. Untracked work note

`rpcs3/tests/test_ppu_partial_store.cpp` is present but untracked at this
baseline and is not in `rpcs3/CMakeLists.txt`. Do not sweep it into unrelated
commits; it is the uncommitted STVLX/STVRX test for **CPU-17 / T-H3** and should
be landed by its owner with the corresponding translator change and CMake entry.
