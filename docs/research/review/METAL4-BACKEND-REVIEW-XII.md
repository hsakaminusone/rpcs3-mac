# Metal 4 backend and Apple silicon CPU — Review XII

**Scope.** The 38 commits `6fea8bfbe..43855b148` on `metal4-dev` (the work done in response to Review XI), a trace of the backend at `43855b148`, and the three open-work documents (`METAL4-OPEN-TODO.md`, `METAL4-TODO.md`, `DESIGN-REMAINING.md`). `release/metal4` was checked at `3b4d368b6`.

**Updated 2026-12-27.** Added the CPU findings (§13), the full GPU and CPU roadmaps (§12, §14), targets (§15) and one combined patch plan (§16). `upstream/master` was checked at `127867be7`.

**Method.** Static only: source, `git show`, `rg`, and the macOS 27.3 SDK headers. RPCS3 was not built or run. The exceptions are one `ctypes` query of `maxTextureBufferWidth` and the small standalone CPU probes in §14.1, all on the M5 Pro. The CPU sections also use Apple, Arm and LLVM documentation and current GitHub issues (§17). The patches below have **not been compiled**. No RPCS3 performance number here is new.

**Labels.** **VERIFIED**: the code was read and traced to its consequence. **REASONED**: the consequence follows from the code but depends on timing, the display or the driver, and was not observed.

**How to read.** §0 verdict and fix order. §1 status of every Review XI item. §2–§4 findings with fixes. §5 performance. §6 partial implementations and hacks. §7 designs. §8 corrections to the TODO documents. §9 tests. §10 workflow map. §11 what was checked and is right. §12 GPU roadmap. §13 CPU findings. §14 CPU roadmap. §15 targets. §16 combined patch plan. §17 sources.

---

## 0. Summary

**Verdict: not production-ready.** Most Review XI fixes are correct. Four GPU-side problems and three CPU problems must be fixed before the next release cut. All seven are on `release/metal4` as well.

GPU and shared code:

1. **XII-1 (Critical).** Zero-copy vertex streams let the GPU read live guest memory after the guest has been told it may reuse it.
2. **XII-3 (High).** `VNMSUBFP` still returns a NaN with the wrong sign. **My Review XI recipe for XI-5 was wrong**, and it was implemented as written.
3. **XII-4 (High).** The new page-protection code can unprotect a page that another texture still depends on. That texture then goes stale.
4. **XII-2 (High).** Surface loads copy live guest memory on the GPU timeline. This is the same class of race as XII-1.

CPU (§13):

5. **XII-17 (Critical).** SPU C++ trampolines can return into the `brk #0x99` trap. This is the most likely cause of the reported SIGTRAP; no crash log was available to confirm it.
6. **XII-18 (Critical).** New SPU trampolines are published without an instruction-cache flush. Upstream users see random illegal-instruction crashes from this when the SPU cache is empty.
7. **XII-19 (High).** PPU functions redirected by a game patch can hit the same trap.

**The main GPU design conclusion:** the GPU should never read guest memory that the guest can still write. §7.1 replaces zero-copy with *snapshot streams*: one copy per content version, no per-draw copy or hash, and no race.

**The main CPU design conclusion:** move AArch64 from LLVM's `ghccc` to `preserve_none`. It gives real tail calls and removes the trap, the pass that inserts it and the shared scratch area (§14.3).

| ID | Severity | Area | Label | On release? |
|---|---|---|---|---|
| XII-1 | Critical | Zero-copy vertex streams race the guest | VERIFIED path, REASONED symptom | **yes** |
| XII-2 | High | Surface loads read guest memory at GPU time | VERIFIED path, REASONED symptom | **yes** |
| XII-3 | High | `VNMSUBFP` NaN sign inside the default-NaN scope | VERIFIED | **yes** |
| XII-4 | High | Page protection released under a neighbour | VERIFIED path, REASONED symptom | **yes** |
| XII-5 | Medium | Fullscreen request can be swallowed for good | REASONED | **yes** |
| XII-6 | Medium | Interpreter pipelines never reach the archive | VERIFIED | **yes** |
| XII-7 | Medium | Flexible pipelines have no second tier | VERIFIED | **yes** |
| XII-8 | Medium | Pacer targets the vblank rate, not the game's flip rate | VERIFIED | **yes** |
| XII-9 | Medium | vsync off still displays at most `vblank_rate` frames | REASONED | **yes** |
| XII-10 | Low | A first hang can downgrade a latched `ignored` fault | VERIFIED path | **yes** |
| XII-11 | Low | Page policy never decays and survives a game change | VERIFIED | **yes** |
| XII-12 | Low | Index conversion imports guest memory it does not read | VERIFIED | not checked |
| XII-13 | Low | MetalFX scaler is created synchronously on resize | VERIFIED path | not checked |
| XII-14 | Low | Workaround table is mostly not a workaround table | VERIFIED | not checked |
| XII-15 | Low | Removed settings are dropped without migration | VERIFIED | not checked |
| XII-16 | Low | Dead pacing field and contradictory comments | VERIFIED | not checked |
| XII-17 | Critical | SPU C++ trampolines return into `brk #0x99` | VERIFIED path | **yes** |
| XII-18 | Critical | SPU code published without a cache flush | VERIFIED | **yes** |
| XII-19 | High | PPU far-jump stubs return into `brk #0x99` | VERIFIED path, REASONED symptom | **yes** |
| XII-20 | Medium | SPU Giga mode real functions | VERIFIED path, REASONED symptom | **yes** |
| XII-21 | Medium | Fault handler rejects register-offset accesses | VERIFIED | **yes** |
| XII-22 | Medium | LLVM cannot compile some SPU blocks | Upstream report | not checked |
| XII-23 | Low | Correction: 128-byte padding shows no gain on M5 Pro | Measured | — |
| XII-24 | Low | The PPU cache fingerprint omits the AArch64 pass | VERIFIED | not checked |

**Fix order:** XII-17 → XII-18 → XII-19 → XII-1 → XII-2 → XII-3 → XII-4, then cut a release. The full order is in §16.

---

## 1. Status of Review XI

| Item | Status | Note |
|---|---|---|
| XI-1 topology / MFC sysctl | Fixed | |
| XI-2 present drop ledger | Fixed | |
| XI-3 SPU concurrency | Fixed | |
| XI-4 PPU translator stop check | Fixed | |
| **XI-5 `VNMSUBFP`** | **Not fixed** | The recipe was wrong; see XII-3 |
| XI-6 fullscreen | Mostly fixed | The new pending-target state can stick; see XII-5 |
| XI-7 feedback overflow | Fixed | Storing `ignored` unconditionally is right, because it is the most severe value. See XII-10 for a different latch site |
| XI-8 ZCULL `query_ready` | Fixed | |
| XI-9, XI-10, XI-12 | Fixed | |
| XI-11, XI-13 | Closed as wording | |

---

## 2. Critical and High

### XII-1 — Zero-copy vertex streams race the guest — VERIFIED path, REASONED symptom

**What is wrong.** A draw with one interleaved block binds an `R8Uint` texture-buffer view directly over guest memory. The GPU reads those bytes when the command buffer *executes*. The guest may overwrite them as soon as RSX *reports progress*, which happens earlier.

**Where.**
- `MTLDrawEmit.cpp`, vertex upload: the `persistent_view` block calling `guest_texture_for`.
- `MTLResourceManager.cpp`: `guest_texture_for`, `make_guest_view`.
- `NV47/HW/nv406e.cpp`: `set_reference` calls `sync()` and then stores `dma.ref`. That path does not wait for the GPU.

**Why it matters.**
1. A game writes vertices, issues draws, writes `REF`, waits for it, and reuses the buffer. This is the `cellGcmFinish` pattern.
2. `REF` is published when the FIFO *parses* it. With the ring copy the vertices had already been copied by then, so this was safe.
3. With the view, up to three frames of GPU work may still need the old bytes. The result is torn or exploding geometry that depends on timing.

Two further problems:
- **Stale bytes.** The ring copy reads through `vm::_ptr`, so reading a page owned by an unflushed render target faults and flushes it. The view skips that and reads whatever is in memory.
- **Wide reach.** `maxTextureBufferWidth` is 1,073,741,697 on the M5 Pro, so the 256 MB local-memory window always qualifies. Main memory qualifies wherever an import already covers the range.

**Exact change (do this now).** Delete the fast path and its helpers.

In `MTLDrawEmit.cpp`:
- Remove the `MTL::Texture* persistent_view` declaration and the `if (required.first && ...)` block that fills it.
- `bool cacheable = !persistent_view && required.first && ...` → `bool cacheable = required.first && ...`
- `if (required.first && !persistent_cached && !persistent_view)` → `if (required.first && !persistent_cached)`
- Bind the ring unconditionally:

```cpp
const u64 persistent_stream_id = frame.constants.persistent_stream().resource_id()._impl;
```

In `MTLResourceManager.{h,cpp}`: remove `guest_texture_for`, `make_guest_view`, `m_window_view`, `guest_block::view` and their release sites. Remove `max_texture_buffer_length` from `MTLDevice` if nothing else uses it.

Do not keep it behind a setting. It is unsafe by construction, and §7.1 gives the speed back safely.

**Why not make `REF` wait for the GPU instead?** That serialises CPU and GPU at every `cellGcmFinish`, and would cost far more than the copy.

**How to check.** `rg guest_texture_for rpcs3` returns nothing. On device, compare `draw/vertex upload` time before and after on the Demon's Souls route.

**Commit.** `rsx/metal4: copy vertex streams at record time instead of reading guest memory on the GPU`

---

### XII-2 — Surface loads copy live guest memory at GPU time — VERIFIED path, REASONED symptom

**What is wrong.** `surface::load_background` encodes `copyFromBuffer(guest import → staging)`. That copy runs at GPU execution time, so it has the same race as XII-1. `convert_indices` already takes the safe approach, and its own comment explains why.

**Where.** `MTLSurface.cpp`, three sites:

| Line | Path |
|---|---|
| ~1061 | Depth decode on the GPU (`gpu_decode`) |
| ~1246 | Colour or depth with a byte swap |
| ~1280 | Colour with no byte swap (direct guest → texture) |

The CPU branches beside them are already correct.

**Why it matters.** A game that writes a background into a render target, draws over it and then recycles the memory can get the *new* bytes in the *old* surface. The symptom is a one-frame flash of wrong content. That resembles part of the Demon's Souls strobe, but I have no evidence linking the two.

**Exact change.** Copy on the CPU into the staging buffer while recording, and keep the swap and decode on the GPU.

Site ~1246:

```cpp
const u8* guest = m_resources->guest_contents_for(base_addr, staging_size);

if (!guest)
{
	return false;
}

// The guest may reuse this range as soon as RSX reports progress, which is
// before the GPU runs this encoder.  Snapshot it now.
std::memcpy(staging.data, guest, staging_size);

if (!cmd.can_swap_bytes(element_size))
{
	swap_guest_words(staging.data, staging_size, element_size);
}
else if (!cmd.swap_bytes(encoder, staging.buffer, staging.offset, staging_size, element_size))
{
	// The refusal can come after the dispatch was encoded, so a CPU swap here
	// could exchange the bytes twice.
	return false;
}
```

Do not fall back to a CPU swap when `swap_bytes` fails. `apply_typeless_shuffle` ends with `return emit_barrier(...)`, which can fail *after* the dispatch is encoded. The depth path (~1061) has exactly that fallback today, so a refused final barrier would swap its bytes twice. Make it `return false` too.

Site ~1061: base the `gpu_decode` decision on `guest_contents_for(...) != nullptr` and the element-size test, and replace the first `copyFromBuffer` with `std::memcpy(packed.data, guest, guest_bytes)`. Leave the rest unchanged, apart from the fallback noted above.

Site ~1280: allocate staging of `guest_size`, `memcpy`, then copy staging → texture.

**Cost.** One CPU copy per surface load. A 1280×720×4 surface is about 3.7 MB. Loads happen when a surface is created or its memory changed, not per draw. If a title loads every frame, use §7.1's snapshot cache here too.

**How to check.** `guest_buffer_for` should then have no caller that encodes a GPU *read* of guest data, apart from diagnostics. Label *writes* are a separate, intended use.

**Commit.** `rsx/metal4: snapshot guest memory at record time for surface loads`

---

### XII-3 — `VNMSUBFP` still returns a NaN with the wrong sign — VERIFIED

**What is wrong.** Review XI said to remove `VNMSUBFP` from the list of handlers that enable the default-NaN scope. That only stops it *enabling* the scope. The scope is **per function**, so another instruction can still enable it:

1. A function contains `VADDFP` and `VNMSUBFP`. `VADDFP` sets `has_vector_fp_result`.
2. `m_use_default_nan_scope` becomes true for the whole function.
3. `VecHandleResult` skips `VecHandleNan` for every vector result in it.
4. `VNMSUBFP` computes `-fmuladd(...)`. The FPU produces `0x7FC00000`, and the negation makes it `0xFFC00000`. PowerPC requires `0x7FC00000`.

**Where.** `PPUTranslator.cpp`, the scan loop in `Translate`. `test_ppu_default_nan.cpp` tests the CPU mode only, so it cannot catch this.

**Exact change.** Let the instruction veto the scope. It must be a separate flag, because the existing branch stops looking once `has_vector_fp_result` is set.

```cpp
bool has_scalar_fp = false;
bool has_vector_fp_result = false;
bool has_negated_fp_result = false;
```

Inside the loop, before the `primary == 59 || primary == 63` test:

```cpp
if (s_ppu_decoder.decode(op) == &PPUTranslator::VNMSUBFP)
{
	// The result is negated after the FP unit has produced its default NaN,
	// so the hardware mode cannot give the PowerPC sign.
	has_negated_fp_result = true;
}
```

And after the loop:

```cpp
m_use_default_nan_scope = gv_has_default_nan_mode && g_cfg.core.ppu_fix_vnan &&
	has_vector_fp_result && !has_scalar_fp && !has_negated_fp_result;
```

**Trade-off.** Functions containing `VNMSUBFP` lose the optimisation. The finer alternative is to call `VecHandleNan` directly in the three `VNMSUBFP` exits and keep the scope. Start with the veto, which is easy to verify, and refine only if a profile shows a need.

**Cache.** This changes generated code. No manual version bump is needed: the PPU object name includes a fingerprint of `PPUTranslator.cpp`, so old modules are rebuilt.

**How to check.** Add the translator-level test in §9.

**Commit.** `ppu: do not use the default-NaN scope in functions that negate an FP result`

---

### XII-4 — Page protection is released under a neighbour — VERIFIED path, REASONED symptom

**What is wrong.** Host pages are 16 KB and guest textures are often smaller, so two sections can share one page. Two new paths set pages to read/write without asking whether another section still needs them:

1. **`buffered_section::protect`.** When the protected range shrinks, for example after a page retires to hash-on-use, it calls `memory_protect(old part, rw)` directly.
2. **`sync_protection`.** When the hashed edge of a hybrid section changed, it calls `unprotect()`, which releases *all* its remaining protected pages.

**Where.** `Common/texture_cache.cpp` (`buffered_section::protect`) and `Common/texture_cache_utils.h` (`sync_protection`). The normal invalidation path, `unprotect_set`, handles this properly with `sections_to_exclude`. Its comment warns that otherwise "the page protections will end up incorrect and things will break".

**Why it matters.** Sections A and B share page P. A releases P. B still has `locked == true` and believes P is protected, so it does not hash it. The guest writes B's data, no fault occurs, and B keeps showing the old texture. If B is a render target with `no` access, a guest *read* also returns stale memory instead of triggering a flush.

**Exact change.** Send every release through one function that knows about the other sections.

In `buffered_section`, add a hook and use it at the four `memory_protect(..., rw)` calls inside `protect`:

```cpp
// Pages this section no longer needs.  The cache overrides this so that a
// page shared with another locked section keeps that section's protection.
virtual void release_pages(const address_range32& range)
{
	rsx::memory_protect(range, utils::protection::rw);
}
```

In `cached_texture_section`:

```cpp
void release_pages(const address_range32& range) override
{
	m_tex_cache->release_protection(range, derived());
}
```

In `texture_cache`:

```cpp
// Caller holds m_cache_mutex for writing.
void release_protection(const address_range32& range, const section_storage_type* self)
{
	address_range_vector32 to_rw, to_ro, keep_no;
	to_rw.merge(range);

	for (auto it = m_storage.range_begin(range, locked_range, true); it != m_storage.range_end(); ++it)
	{
		auto& tex = *it;

		if (&tex == self || !tex.is_locked(true))
		{
			continue;
		}

		address_range32 held = tex.get_locked_range();
		held.intersect(range);

		if (!held.valid())
		{
			continue;
		}

		to_rw.exclude(held);

		if (tex.get_protection() == utils::protection::no)
		{
			keep_no.merge(held);
		}
		else
		{
			to_ro.merge(held);
		}
	}

	for (const auto& r : keep_no)
	{
		if (r.valid()) to_ro.exclude(r);
	}

	for (const auto& r : to_rw)
	{
		if (r.valid()) rsx::memory_protect(r, utils::protection::rw);
	}

	for (const auto& r : to_ro)
	{
		if (r.valid()) rsx::memory_protect(r, utils::protection::ro);
	}
}
```

It works out the final state *before* changing anything. Unprotecting first and re-protecting afterwards would leave a window in which a guest write goes unseen.

**Check these while implementing:**
- `sync_protection` has four callers (`texture_cache.h` ×3, `texture_cache_utils.h:692`). Confirm each holds the cache lock exclusively.
- `buffered_section` declares no virtual functions today, so the hook adds a virtual table to it. If that is unwelcome, pass the released ranges back to the caller instead.
- The non-Metal backends share this code. On 4 KB hosts sharing is rarer, but the fix is equally correct there.
- The mirror image: a section *acquiring* `ro` on a page a neighbour holds as `no` would weaken it. `protect` applies `new_prot` without checking. §7.2 closes both directions.

**How to check.** Add the neighbour tests in §9.

**Commit.** `rsx/common: keep a shared host page protected while another section relies on it`

---

## 3. Medium

### XII-5 — A fullscreen request can be swallowed for good — REASONED

**What is wrong.** `set_fullscreen` stores `m_native_fullscreen_target` when it starts a transition. Only `QEvent::WindowStateChange` clears it. If AppKit refuses or cancels the transition, no state change arrives. Every later request then only overwrites the target and returns, and `is_fullscreen_window()` keeps reporting the wrong state.

**Where.** `rpcs3qt/gs_frame.cpp` (`is_fullscreen_window`, `set_fullscreen`, the event handler) and the matching `.mm` helper.

**Exact change.**
1. In the `.mm` helper, observe `NSWindowDidEnterFullScreenNotification` and `NSWindowDidExitFullScreenNotification`, and use them to report completion. The failure callbacks (`windowDidFailToEnterFullScreen:` and `windowDidFailToExitFullScreen:`) are **delegate methods, not notifications**, and Qt owns the window delegate. Do not replace it.
2. Cover failure with a timer that reads the real state:

```cpp
// after m_native_fullscreen_target = fullscreen;
QTimer::singleShot(3000, this, [this, serial = ++m_fullscreen_serial]()
{
	if (serial != m_fullscreen_serial || !m_native_fullscreen_target)
	{
		return;
	}

	// AppKit reports a refused transition only to the window delegate, which Qt
	// owns.  Drop the pending target so the next request is not swallowed.
	m_native_fullscreen_target.reset();
});
```

Increment `m_fullscreen_serial` when the target is cleared normally, so an old timer cannot affect a new transition.

**Commit.** `qt/macos: recover when a native fullscreen transition does not complete`

---

### XII-6 — Interpreter pipelines never reach the pipeline archive — VERIFIED

**What is wrong.** With archive rotation on, the interpreter links through `fixed_compiler()`, which has no serializer (`MTLGSRender.cpp:642`). New archives therefore never contain interpreter pipelines. They still load from archives captured by older builds, but once those age out (`keep = 32`) every start recompiles them.

**Why it matters.** The interpreter exists to hide compile stutter. It should be the best-cached set of pipelines, not the only uncached one. The fill, blit, overlay and upscaler pipelines have the same gap, but they are few.

**Exact change.** The interpreter holds a raw compiler pointer, and rotation would leave that dangling. Take a reference per link instead:

1. Expose the current rotating compiler from `device` as a retained `ref<MTL4::Compiler>`, read under the rotation lock.
2. In `interpreter_cache::link_pipeline`, capture that `ref` in the `link` lambda instead of `m_compiler`.
3. Count the link in the same in-flight counter that recompiler links use, so rotation waits for it before flushing the serializer.
4. Keep `fixed_compiler()` for shader-library compilation and for MetalFX.

**Alternative.** A second serializer and a separate archive (`interpreter-<device>-<build>.bin`), written once after `warm()`. It never rotates, so it avoids step 3. **I recommend this one**: the set is small and fixed per build.

**Commit.** `rsx/metal4: archive the interpreter pipelines`

---

### XII-7 — Flexible pipelines have no second tier — VERIFIED

**What is wrong.** The body/specialize split matches the SDK. Three parts are missing:

1. **No background full compile.** A specialized pipeline stays specialized for the whole session. The intended pattern is to use it at once and replace it with a fully compiled one later. The size of the GPU cost has not been measured here.
2. **Failure is permanent.** `get_or_build` sets `failed = true` after any null result, including a transient one.
3. **No bound.** `m_entries` grows for the session, and bodies are released only at teardown.

**Exact change.** The full design is in §7.3. For item 2 alone:

```cpp
// entry: replace `bool failed` with
u8 failures = 0;

// in get_or_build
if (body_entry->failures >= 3)
{
	return nullptr;
}
...
body_entry->state = state;
if (!state)
{
	++body_entry->failures;
}
```

**Commit.** `rsx/metal4: retry a flexible pipeline body after a transient failure`

---

### XII-8 — The pacer targets the vblank rate, not the game's flip rate — VERIFIED

**What is wrong.** The comments in `MTLPresentPacer.h` say it paces at "the guest flip rate" and describe 30 fps on a 120 Hz panel. `update_vsync` passes `g_cfg.video.vblank_rate`, normally 60. A 30 fps game is therefore held for about one 60 Hz period, and uneven frames (16 ms, 50 ms) reach the screen uneven.

**Why it matters.** The target title is a 30 fps game. This feature is meant to give it even frames, and currently does not.

**Exact change.** Estimate the flip period from the flips.

```cpp
// MTLPresentPacer.h
class flip_cadence
{
public:
	// Returns a period in seconds, or 0 while there is no stable answer.
	f64 observe(f64 now, f64 refresh)
	{
		const f64 interval = m_last > 0.0 ? now - m_last : 0.0;
		m_last = now;

		if (!(refresh > 0.0) || interval <= 0.0 || interval > 0.25)
		{
			// A pause or a load screen is not a cadence.
			m_count = 0;
			m_streak = 0;
			return m_stable;
		}

		m_window[m_count++ % m_window.size()] = interval;

		if (m_count < m_window.size())
		{
			return m_stable;
		}

		auto sorted = m_window;
		std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());

		const u32 multiple = std::max<u32>(1, static_cast<u32>(std::lround(sorted[sorted.size() / 2] / refresh)));

		// Several agreeing answers in a row, so one slow scene does not re-pace.
		m_streak = multiple == m_candidate ? m_streak + 1 : 0;
		m_candidate = multiple;

		if (m_streak >= 8)
		{
			m_stable = multiple * refresh;
		}

		return m_stable;
	}

private:
	std::array<f64, 9> m_window{};
	usz m_count = 0;
	f64 m_last = 0.0;
	f64 m_stable = 0.0;
	u32 m_candidate = 0;
	u32 m_streak = 0;
};
```

Stamp the flip time on the **RSX thread** and carry it in `present_request`. Measuring on the present thread would measure the display, not the game. In `update_vsync`, use `1 / stable` as `target_hz` when it is non-zero, otherwise keep `vblank_rate`.

Leave the display link at `vblank_rate`. If it ran at 30 Hz, a frame that just misses a tick would wait a further 33 ms.

**How to check.** Unit tests: steady 33 ms on 60 and 120 Hz panels; jittered 16/50 ms; a 60→30 change; a pause.

**Commit.** `rsx/metal4: pace presents to the measured flip rate`

---

### XII-9 — vsync off still displays at most `vblank_rate` frames — REASONED

**What is wrong.** The display link's `preferredFrameRateRange` is fixed to `vblank_rate` in every vsync mode, and it is the only source of drawables. With vsync off:
- At most about 60 frames per second can be shown. Extra flips are dropped from the two-entry present queue. Emulation itself is not blocked.
- A drawable that arrives with no request pending is released, so each composition waits for the *next* tick. That adds up to one interval of latency.

**Exact change.** In `update_vsync`:

```cpp
m_target_rate.store(mode == vsync_mode::off ? refresh_hz : target_hz, std::memory_order_release);
```

This raises the limit to the panel rate. For a truly uncapped mode, use `nextDrawable` on the present thread when vsync is off. That thread may block safely, because the RSX thread no longer waits on it.

**Commit.** `rsx/metal4: run the display link at panel rate when vsync is off`

---

## 4. Low

### XII-10 — A first hang can downgrade a latched `ignored` fault — VERIFIED path

`process_feedback` stores `hang` unconditionally for a non-repeated hang. If `ignored` is already latched and not yet consumed, the queue rebuild is skipped. The unsynchronised path already guards against this with a compare-exchange. Use one helper for every store:

```cpp
void raise_queue_fault(queue_fault next)
{
	const auto rank = [](queue_fault fault) -> u32
	{
		switch (fault)
		{
		case queue_fault::ignored: return 3;
		case queue_fault::hang: return 2;
		case queue_fault::unsynchronised: return 1;
		default: return 0;
		}
	};

	queue_fault current = m_queue_fault.load(std::memory_order_acquire);

	while (rank(next) > rank(current) &&
		!m_queue_fault.compare_exchange_weak(current, next, std::memory_order_acq_rel))
	{
	}
}
```

The enum's numeric order is not its severity order, so do not compare the values directly.

### XII-11 — Page policy never decays and survives a game change — VERIFIED

After 16 false-sharing faults a page is hashed for the rest of the process. The table is a function-local static, so the next game inherits it. Add `reset_host_page_policy()`, called when the texture cache is destroyed. For decay, halve each fault count every 600 frames, and return a retired page to protection only when no section currently uses it.

### XII-12 — Index conversion imports guest memory it does not read — VERIFIED

`convert_indices` calls `guest_buffer_for`, which can create and keep a new import, and then copies the indices with the CPU. The buffer is used only for a bounds check. Replace the lookup and clamp with `vm::check_addr(request.address, vm::page_readable, src_bytes)`. This removes residency churn and import-cap pressure.

### XII-13 — MetalFX scaler is created synchronously on resize — VERIFIED path

`acquire_scaler` builds a scaler on the present thread at the first frame of each new size. A live resize produces many sizes. Wait until the size has been stable for about 10 frames and use the bilinear compose until then. Also cache per input size: dynamic-resolution games will otherwise cycle through `max_cached_scalers`.

HDR float sources are declined and use the compose filter. That is a reasonable limit; say so in the setting's tooltip.

### XII-14 — The workaround table is mostly not a workaround table — VERIFIED

`workaround_applies` is consulted for the depth-bounds gate only. `relaxed_math` is a user preference. Either route every driver workaround through the table, with its OS range and a radar or issue link, or delete the table and keep the one gate as a named feature check. Hide the "disable workarounds" mask outside developer mode, because disabling the depth-bounds gate on Apple9 enables a path that was gated for a reason.

### XII-15 — Removed settings are dropped without migration — VERIFIED

`Disable MSL Fast Math` and `Metal GPU memory budget (MB)` no longer appear anywhere in the source. A user who had disabled fast math to fix a game silently loses that fix. On config load, map `Disable MSL Fast Math: true` to `Metal Shader Math Mode: Safe`, and the old budget to the unified limit. Log one line for each.

### XII-16 — Dead pacing field and contradictory comments — VERIFIED

- `m_present_interval` is only used by a debug trace line. Remove it.
- `submit_present_request` says "the RSX thread waits here", and then "the queue is a ring, not a wait". The second is true. Delete the first.

---

## 5. Performance

Nothing has been measured since 2026-12-06. Rank these only after a run.

| ID | Cost | Evidence | Action |
|---|---|---|---|
| P-1 | The vertex cache hashes the whole range on every lookup, and again on store | `rsx_cache.h` `hash_vertex_range`: one serial multiply per 8 bytes | A miss costs two hashes and a copy. Skip the cache below about 4 KB, and use the four-lane hash that `buffered_section` already has. §7.1 removes the hash |
| P-2 | XII-1's fix restores a copy per draw | §2 | Measure it. §7.1 is the answer if it matters |
| P-3 | Hash-on-use pages are hashed at every lookup | `buffered_section::sync` | Remember "already verified this draw batch" per section, cleared at each sync point |
| P-4 | Interpreter pipelines are recompiled each start once old archives age out | XII-6 | Separate interpreter archive |
| P-5 | Specialized pipelines stay in the draw path | XII-7 | §7.3 |
| P-6 | An emptied heap leaves and re-enters the residency set, and the removal flushes immediately | `mark_purgeable` | Mark a heap volatile only after it has stayed empty for some frames; batch the flush |
| P-7 | MetalFX adds two all-stage queue barriers per frame | `encode_spatial_scaler` | Narrow to the producer and consumer stages |
| P-8 | A present snapshot copy on every flip | `METAL4-OPEN-TODO.md` PF-8 | Skip it when the source is not written before the composition completes |
| P-9 | Semaphore spin, 12.6% of wall time when last measured | L30 | Re-measure after the fast-path fix |

---

## 6. Partial implementations and hacks

### 6.1 Partial implementations

| Feature | Present | Missing |
|---|---|---|
| Flexible pipelines | Body and specialization | Background full compile, retry, bound, interpreter coverage (XII-7) |
| Frame pacing | Hold duration with feedback | The real flip rate (XII-8), an uncapped mode (XII-9) |
| Zero-copy vertices | The view | Any safety against guest writes (XII-1) |
| Hybrid page protection | Per-page retirement | Ownership of shared pages (XII-4), decay, reset (XII-11) |
| Pipeline archives | Rotation for recompiled programs | Interpreter and helper pipelines (XII-6) |
| MetalFX | Spatial, 8-bit formats | Resize handling (XII-13). Temporal scaling needs motion vectors, which RSX does not provide |
| Workaround table | One entry in real use | Everything else (XII-14) |
| `force_high_precision_z_buffer` (F9) | Greyed out in the UI | The mapping itself; still reported as ignored |
| `gcm_format_desc.h` (T-18) | Shared table and round-trip tests | `guest_argb_bits` is used by tests only. No backend derives its swizzle from it |

### 6.2 Hacks and workarounds still in the tree

| Item | Why it is there | How it goes away |
|---|---|---|
| ST-6: the RSX thread faults on its own protected page and flushes in place | 16 KB pages, upstream issue #19610 | Trace the access. §7.2 makes the owner visible |
| Depth-bounds gate on Apple9 | Driver behaviour | Keep it, with an OS range and a re-test note |
| Drawable retry, up to three refresh intervals | Resize and pool misses | Acceptable: it runs on the present thread |
| `metal_disable_workarounds` mask | Development | Hide outside developer mode |

---

## 7. Designs

### 7.1 Snapshot streams (replaces zero-copy)

**Goal.** No per-draw copy or hash for static geometry, and no GPU read of memory the guest can write.

**Idea.** Copy a range once into GPU-owned memory. Write-protect the guest pages *only to learn that they changed*. A guest write invalidates the snapshot but never touches the bytes the GPU is reading.

| | Ring copy | Zero-copy (now) | Snapshot stream |
|---|---|---|---|
| Copy per draw | yes, unless cached | no | no |
| Hash per draw | yes | no | no |
| Safe against guest reuse | yes | **no** | yes |
| Memory | ring | none | bounded cache |

Write-protecting the guest pages and binding them directly is *not* enough. On a fault the guest must be allowed to continue, and the GPU could still be reading. The copy is what makes it safe.

**Structure.**

```cpp
struct stream_snapshot
{
	address_range32 guest;     // exact byte range
	MTL::Buffer* buffer;       // from a dedicated heap class
	u64 offset;
	std::atomic<bool> valid;   // cleared by the write fault
	u64 last_used_frame;
	u32 stable_frames;         // promotion counter
};
```

**Rules.**
1. **Start in the ring.** Every range uses today's ring copy.
2. **Promote** when the same range and content has been seen in 3 consecutive frames and is at least 16 KB. Smaller ranges are not worth a page fault.
3. **To promote:** protect the pages read-only first, *then* copy, then set `valid`. In the other order, a write between the copy and the protection is lost.
4. **On a write fault:** clear `valid` and release the pages through §7.2. Do not free the buffer.
5. **On lookup:** if `valid`, bind it. Otherwise use the ring and restart the counter.
6. **Free** a snapshot through `defer_release`, so in-flight work keeps it.
7. **Demote for good** after 3 invalidations within 60 frames. That range is dynamic.
8. **Cap** at 64 MB on 8 GB devices and 256 MB elsewhere, least recently used first, charged to its own ledger class.
9. **Copy through `vm::_ptr`**, so an overlapping render target is flushed first.

**Writes that do not fault.** SPU DMA and `sudo` writes can bypass page protection. Before starting, confirm that every such path reaches the same invalidation the texture cache relies on. If one does not, this design inherits the hole.

**Order.** Needs §7.2 first. Then vertices, then surface loads (XII-2), then index buffers.

**Accept it only if** a measurement shows lower RSX-thread time than the ring copy.

### 7.2 One owner for page protection

**Goal.** No code sets a page's protection by looking only at its own needs. This replaces the XII-4 patch in the long run and closes the acquire direction too.

```cpp
class page_protection_table
{
	// One entry per host page.
	struct entry { u16 readers_blocked; u16 writers_blocked; };

public:
	void acquire(address_range32 pages, utils::protection prot);
	void release(address_range32 pages, utils::protection prot);
	void change(address_range32 pages, utils::protection from, utils::protection to);
};
```

- The effective protection is `no` if `readers_blocked > 0`, else `ro` if `writers_blocked > 0`, else `rw`.
- `mprotect` is called only when the effective value changes, and neighbouring pages with the same result are merged into one call. This should also reduce the number of system calls.
- Every client uses it: texture sections, ZCULL report pages, program write-watch, snapshot streams.
- In debug builds, compare the table with the sections' own state at each frame end.

**Migration.** (1) Add the table and tests. (2) Run it beside the current code in debug builds and log differences. (3) Switch `buffered_section`. (4) Switch `unprotect_set`, which then no longer needs its exclusion logic. (5) Switch ZCULL. Each step is its own commit.

### 7.3 Two-tier flexible pipelines

```
first use ──► specialize body (fast) ──► draw
                     │
                     └─► queue full compile (background) ──► swap at frame start
```

1. When a specialization succeeds, queue `{program ids, properties}` on a low-priority worker.
2. Order the queue by draw count, so visible pipelines are finished first.
3. Pause it while first-use compiles are pending. First use always wins.
4. Publish into an atomic pointer on the pipeline. The RSX thread adopts it at the start of a frame, never mid-pass, and releases the old state with `defer_release`.
5. Give the full compile the serializing compiler, so the archive holds the final version and the next start skips tier one.
6. On the A18 Pro use one worker at utility QoS, and stop under thermal pressure.
7. Release a body after all its known specializations have been fully compiled and it has been idle for 600 frames.

**Counters:** specialized draws per frame, full compiles pending, swaps. The first should fall to zero in a steady scene.

### 7.4 Pass merging and tile memory

*Extended by §12.4, which adds colour attachment mapping as the first candidate.*

The recorded decision (defer behind the PF-18 gate) is right. The order to use when it opens:

1. **Measure** pass count, `pass_restarts` and store bytes per frame. Stop if passes are not the bottleneck.
2. **Remove avoidable restarts**: uploads and readbacks that split a pass. Move uploads to a pre-pass encoder when nothing earlier in the pass depends on them.
3. **Programmable blending** for draws that sample their own target. This replaces the feedback-loop copy.
4. **Tile shaders** for in-pass resolves only after 1–3.

### 7.5 Replay harness

This is the most valuable missing piece. Every finding in this review came from reading, and XII-3 shows that a careful reading, mine, can still be wrong.

1. **Device harness (T-13).** One test binary: upload → sample → readback for each format.
2. **Capture replay.** Replay an RSX capture headless for N frames and hash the present source.
3. **Golden images (T-14).** Compare Metal with Vulkan on MoltenVK, with a tolerance mask.
4. **Race tests.** Replay with guest memory scribbled over right after each `REF`. A correct backend gives the same image. **This would have caught XII-1 and XII-2.**
5. **CI** on an Apple-silicon runner with the validation layer on.

Item 4 is cheap once item 2 exists. Do it early.

### 7.6 Still pending from Review XI §12

- **Demon's Souls strobe:** root cause unknown, probes not run. After XII-1, XII-2 and XII-4 are fixed, look again *before* running them. Those three are all timing-dependent, content-corrupting bugs.
- **A18 Pro measurement:** none since 2026-12-06.
- **Indirect command buffers and direct shader emission:** deferred, and I agree.
- **Release engineering:** notarisation, symbol upload, crash reporting, CI build of the scrubbed tree.
- **Large files (H-4):** wait for §7.5.

---

## 8. Corrections to the TODO documents

| Document | Says | Actual at `43855b148` |
|---|---|---|
| `METAL4-OPEN-TODO.md` §8 | XI-1..XI-13 implemented | XI-5 is not fixed (XII-3) |
| `METAL4-OPEN-TODO.md` §2, T-18 | `gcm_format_desc.h` is absent | It exists, with round-trip tests. What is missing is a backend that uses `guest_argb_bits` |
| `METAL4-OPEN-TODO.md` §1 | Only two open code items | Add XII-1 to XII-16 |
| `METAL4-OPEN-TODO.md` §2, §5, §10 | `test_ppu_partial_store.cpp` is untracked in the working tree | It is not in this checkout. Find the copy before planning around it |
| `METAL4-OPEN-TODO.md` §8 | S-1 flexible pipelines and S-4 pacer landed | Landed in part (XII-7, XII-8) |
| `METAL4-TODO.md` VX4 | Metal has no vertex-range cache | It has one, with a full-range hash |
| `METAL4-TODO.md` L136 note | The depth load still needs a per-page import | Remapped ranges now get new imports through `note_guest_mapping`. The remaining problem there is timing (XII-2) |
| `METAL4-OPEN-TODO.md` §5 | CPU gaps are CPU-10 to CPU-19 | Add XII-17 to XII-24. The roadmap in §14 now covers the CPU-1x rows |
| `CPU-NATIVE-REVIEW.md` §3.4 | 64-byte spacing causes false sharing on Apple silicon | Not on the M5 Pro (XII-23) |
| `CPU-NATIVE-REVIEW.md` §3.2, §3.3 | Threads use real-time priority 99; Game Mode keys are missing | Both fixed since |
| `METAL4-TODO.md` SY7, SY8 | Needs capture | Still true |

---

## 9. Tests to add

| Test | Covers | Device needed |
|---|---|---|
| Translate a function with `VADDFP` + `VNMSUBFP`, run it with NaN input, expect `0x7FC00000` | XII-3 | no (ARM64 host) |
| Two sections share a 16 KB page; one shrinks; the page stays read-only | XII-4 | no |
| Same, with the neighbour at `no` access: the page stays `no` | XII-4 | no |
| A hybrid section fails its hash; the neighbour's page stays protected | XII-4 | no |
| `raise_queue_fault`: every ordered pair keeps the more severe value | XII-10 | no |
| `flip_cadence`: 30 fps at 60 and 120 Hz, jitter, rate change, pause | XII-8 | no |
| Flexible body: one failure then success returns a pipeline | XII-7 | no |
| Page policy is empty after a reset | XII-11 | no |
| Surface load: overwrite guest memory after recording, before commit; the texture keeps the old bytes | XII-2 | yes |
| The same for a vertex stream | XII-1, §7.1 | yes |

---

## 10. Workflow map at `43855b148`

| Stage | Path | State |
|---|---|---|
| FIFO | `RSXFIFO` → method handlers; `sync_get` publishes the parsed position | Correct |
| Guest sync | `REF`, labels, flip status are published at parse time unless GPU labels are on | By design. Everything the GPU reads must therefore be a snapshot |
| Draw prepare | Framebuffer bind, textures through the shared cache, program lookup | XII-4 affects texture freshness |
| Vertex and index | Ring copy or guest view; indices copied, then converted on the GPU | XII-1; indices are safe |
| Pipelines | Archive → flexible body → full compile fallback; interpreter meanwhile | XII-6, XII-7 |
| Encode | Pass graph chooses the store action at pass close; scheduler emits barriers | No new defect found |
| Surface load | Guest → staging → texture | XII-2 |
| Submit | Commit, ledger record, feedback, confirmation | XII-10 only |
| Readback | Flush queue with bounded waits, CPU encode for depth | No new defect found |
| Present | RSX thread queues (drops the oldest at 2) → present thread → display-link drawable → compose → hold | XII-8, XII-9 |
| Memory | Ledger bands, idle heap release, purgeable heaps, eviction only under system pressure | P-6 |
| Recovery | Fault latch → queue rebuild → renderer recreation | XII-10 |

---

## 11. Checked and right

Do not change these while fixing the rest.

- `convert_indices` snapshots the index bytes at record time.
- Guest remaps replace the old import, with deferred release.
- Residency changes are flushed before the next commit, and re-adding an allocation cancels its pending removal.
- A heap is marked purgeable only when it is completely empty.
- The feedback-overflow path stores the most severe fault.
- `texture_format_is_compatible` accepting A8R8G8B8 over a depth-stencil surface matches Vulkan.
- The vertex interpreter has a step cap (4,352), and the fragment interpreter has a configurable one.
- Draws without a depth mirror are dropped instead of testing against missing data (`c9de9742e`).
- The vertex cache is purged when the ring generation changes and fingerprints the full range.
- The drawable wait runs on the present thread, not the RSX thread.
- A display-link drawable that nobody requested is returned at once.

**Not verified in this review:** the scheduler's cross-frame hazards (SY7, SY8), which need a capture; and whether the GPU-trace capture armed by the screenshot key is fully removed from release builds.

---

## 12. GPU roadmap: what is still needed for a state-of-the-art Metal 4 backend

§2–§4 make the backend correct. This section lists everything after that. Order matters: later stages depend on the measurements and tests from earlier ones.

### 12.1 The bar to beat

- **KosmicKrisp is now the reference, not MoltenVK.** It is Vulkan 1.4 conformant on macOS 26+, and Khronos has deprecated MoltenVK in its favour. Its authors report it slightly ahead of MoltenVK on one GFXBench test.
- **It is not yet good in RPCS3.** Users report Demon's Souls at 23 fps against 30 fps on MoltenVK (M2), and very slow interpreter precompilation ([#19986](https://github.com/RPCS3/rpcs3/issues/19986), [#20217](https://github.com/RPCS3/rpcs3/issues/20217)). It will improve.
- **So the native backend has to win on things a Vulkan layer cannot do well:** fewer passes, tile-memory use, pipeline specialization, frame pacing and memory limits on 8 GB machines. "Faster than MoltenVK" is no longer enough.

### 12.2 Stage G0 — Correct

XII-1 to XII-10, then ST-6 (the RSX-thread self-fault). The two generated-MSL audits still open in `METAL4-OPEN-TODO.md` also belong here:

- **Q-3:** uninitialised private arrays in generated MSL.
- **Q-4:** the FB25499479 shift miscompile.

### 12.3 Stage G1 — Measurable and testable

Nothing below should be merged without this stage.

| ID | Work | State now |
|---|---|---|
| G1-1 | Per-pass GPU timestamps with `MTL4CounterHeap` | No use of counter heaps in the backend, so no per-pass GPU cost is available from them |
| G1-2 | Capture replay, with the memory-scribble race test | Not started (§7.5) |
| G1-3 | Device harness T-13 and golden images T-14 | Not started |
| G1-4 | Three-way comparison: native, MoltenVK, KosmicKrisp, on the same captures | Not started |
| G1-5 | Validation layer over replayed draws in CI | Lifecycle tests only |
| G1-6 | A18 Pro run: frame time, 1% lows, memory, thermal | None since 2026-12-06 |
| G1-7 | Demon's Souls strobe root cause | Unknown. Re-test after XII-1, XII-2 and XII-4 before running the probes |

### 12.4 Stage G2 — Fewer passes and less bandwidth

Every pass boundary on a tile-based GPU stores and reloads attachments. Apple's own porting guidance for Metal 4 puts minimising encoder count first. This is where a native backend can win most.

**G2-1. Colour attachment mapping (new; not in earlier reviews).** A Metal 4 render pass can hold the *superset* of attachments, and `setColorAttachmentMap:` changes which shader output goes to which attachment without ending the pass. The backend does not use it: there is no match for `supportColorAttachmentMapping` or `setColorAttachmentMap` in `rpcs3/Emu/RSX/MTL`.

- *Where it helps:* a game that switches between subsets of the same targets, for example MRT → colour 0 only → MRT. `pass_key` in `MTLFramebuffer.h` holds the colour textures and their count, so each such switch starts a new pass today. How often games do this is not measured.
- *Where it does not:* a change of depth target, size or sample count still needs a new pass.
- *How:*
  1. Add a counter for each pass-break reason: colour subset, new target, depth, upload, readback, feedback loop.
  2. If colour-subset breaks are significant, open the pass with the union of targets seen in the previous frame for the same surface set.
  3. Set `supportColorAttachmentMapping` on the pass and `colorAttachmentMappingState` on the pipelines, and put the mapping state in the pipeline key.
- *Risk:* an attachment that is bound but never written still costs a load and a store. Use the union only when it removes more passes than it adds attachments.

**G2-2. Move uploads and readbacks out of passes** (§7.4 step 2).

**G2-3. Programmable blending for feedback loops** (§7.4 step 3).

**G2-4. Exact store actions.** KosmicKrisp's authors credit dynamic store ops and depth-write narrowing among their gains. Audit ours with G1-1: no store for a depth buffer nobody samples, and no depth *write* state when the draw cannot change depth.

**G2-5. Narrow barriers.** P-7 (MetalFX) first, then every barrier that uses an all-stages mask. Consider fences where one producer feeds one consumer, because a queue barrier affects every encoder with matching stages.

**G2-6. Tile shaders and imageblocks** for in-pass resolves, only if G1-1 shows that resolves matter.

### 12.5 Stage G3 — Less CPU time per draw

| ID | Work | Reference |
|---|---|---|
| G3-1 | One owner for page protection | §7.2 |
| G3-2 | Snapshot streams | §7.1 |
| G3-3 | Rank and fix P-1, P-3, P-6, P-8 and the semaphore spin (P-9) after measurement | §5 |
| G3-4 | Refused compose: 10.1% of flips presented a clear when last measured | L31 |
| G3-5 | Record passes in parallel, with one command allocator per thread | New. Only if the RSX thread is still the limit after G3-1 to G3-3 |
| G3-6 | Indirect command buffers for repeated draw streams | Deferred, optional |

### 12.6 Stage G4 — No compile stutter

1. Interpreter archive (XII-6), body retry (XII-7), two-tier pipelines (§7.3).
2. Offline `.mtl4-json` export (T-17).
3. Direct shader emission without the GLSL → SPIR-V → MSL path. Still deferred. Reopen it only if G1 shows translation time on first use that archives do not hide.

**Exit test:** on a second run of the same route, no draw waits for a compile and none is skipped because of one.

### 12.7 Stage G5 — Presentation

Flip-rate pacing (XII-8), a real uncapped mode (XII-9), MetalFX resize handling (XII-13), fullscreen recovery (XII-5), and confirming on a device that Game Mode turns on.

**Not recommended:** MetalFX temporal scaling and frame interpolation. Both need motion vectors, and RSX games do not provide them. Guessing them from depth would add artefacts to an emulator whose first job is accuracy.

### 12.8 Stage G6 — Ship

- Notarisation and stapling, dSYM upload, a crash-reporting decision. Notarisation has a JIT consequence; see C7-1 in §14.8.
- CI build and tests of the scrubbed tree on every push to `metal4-dev`.
- H-4: split the large files, one stage at a time, with replay as the safety net.
- State the minimum OS clearly. The bundle allows macOS 15.0, but Metal 4 needs macOS 26, so the fallback path on macOS 15 must be tested or the minimum raised.

---

## 13. CPU findings on Apple silicon

The same static method, plus three small standalone probes run on the M5 Pro (§14.1). RPCS3 itself was not built or run. All of these affect **both** branches: `ghc_cpp_trampoline` is identical on `metal4-dev`, `release/metal4`, `cpu-native-p1` and `upstream/master` (`127867be7`).

| ID | Severity | Area | Label |
|---|---|---|---|
| XII-17 | Critical | SPU C++ trampolines return into `brk #0x99` | VERIFIED path; reproduced by others upstream |
| XII-18 | Critical | New SPU code is published without an instruction-cache flush | VERIFIED; reproduced by others upstream |
| XII-19 | High | PPU far-jump stubs return into `brk #0x99` | VERIFIED path, REASONED symptom |
| XII-20 | Medium | SPU Giga mode: real functions return into the sentinel or the wrong caller | VERIFIED path, REASONED symptom |
| XII-21 | Medium | The MMIO fault handler rejects register-offset loads and stores | VERIFIED |
| XII-22 | Medium | LLVM cannot compile some SPU blocks (`Cannot scavenge register`) | Upstream report, not reproduced here |
| XII-23 | Low | The 128-byte padding advice is not supported by measurement | Measured on M5 Pro only |
| XII-24 | Low | The PPU cache fingerprint omits the AArch64 pass | VERIFIED |

### How the sentinel works

LLVM does not tail-call `ghccc` functions on AArch64. A "tail call" is emitted as `bl callee` followed by `ret`, and X30 is not saved. RPCS3's `GHC_frame_preservation_pass::patch_tail_call` puts `brk #0x99` after the call when it assumes the callee never returns. So X30 points at the `brk`, and **any callee that does a plain return traps**. A callee is exempt if its name contains `-pp-`, if it is on the faux list, or if the call is indirect. In those cases the pass reloads X30 with the gateway address.

### XII-17 — SPU C++ trampolines return into the sentinel — VERIFIED path

**What is wrong.** `ghc_cpp_trampoline` moves the arguments and does a plain `br` into C++. X30 still points at the caller's `brk`. The C++ targets do return:

| Target | Returns when |
|---|---|
| `spu_recompiler_base::dispatch` | the second-attempt recovery path is taken, or compilation fails |
| `spu_recompiler_base::branch` | the runtime has no function for this PC |
| `spu_recompiler_base::old_interpreter` | `check_state()` asks the thread to stop |

`main_func` calls `tr_dispatch` directly on a verification mismatch, and `__spu-null` calls `tr_all` directly, which can lead to `tr_dispatch`. Neither name is exempt, so both get the sentinel.

**Evidence from others.** In [#20216](https://github.com/RPCS3/rpcs3/issues/20216), one user added the X30 reload below to fix a separate crash in Modern Warfare 2. Another reports that the same change fixed VSH booting on an M3 Max.

**Exact change.** In `SPUCommonRecompiler.cpp`, `ghc_cpp_trampoline`:

```cpp
c.mov(args[2], a64::x21);
c.mov(args[3], a64::x22);

// The C++ target may return.  The GHC caller's link register points at a
// one-way-call trap, so return to the gateway instead.
c.ldr(a64::x30, arm::Mem(a64::x19, ::offset32(&spu_thread::hv_ctx, &rpcs3::hypervisor_context_t::regs)));

c.mov(a64::x15, Imm(fn_target));
c.br(a64::x15);
```

**To confirm a given crash:** read X30, or the `bl` just before the `brk`. It names the callee. `spu_dispatch` or `spu_dispatcher` means XII-17; `__0x…` means XII-19; `__spu-fx…` means XII-20.

**Commit.** `spu/arm64: return to the gateway from C++ trampolines`

### XII-18 — New SPU code is published without a cache flush — VERIFIED

**What is wrong.** Apple states that instruction caches are not coherent with data caches on Apple silicon, and that `sys_icache_invalidate` must be called before running new code. The Arm manual requires clean, `DSB`, invalidate, `DSB` on the writer, and an `ISB` on **each** core that runs the code.

| Site | `metal4-dev` and `release/metal4` | Upstream |
|---|---|---|
| LLVM objects (`finalizeMemory`, cached objects) | Flushed | **Missing** |
| asmjit functions | Flushed | Barriers only |
| `rebuild_ubertrampoline` | **Missing** | **Missing** |
| `make_branch_patchpoint` | **Missing**, only `ISB; DSB ISH` | **Missing** |

`ISB; DSB ISH` does not invalidate anything, and it is also in the wrong order. Six other places in `PPUThread.cpp`, `SPUCommonRecompiler.cpp` and `SPULLVMRecompiler.cpp` use the same pair.

**Evidence from others.** #20216: on an M3 Max with an empty SPU cache, a stress program crashed on every run without flushes, and in none of 36 runs with all three flushed. Flushing an unrelated buffer did not help, so it is not only timing. This branch already has the third flush, so it is probably less exposed than upstream, but not safe.

**Exact change.**

1. `rebuild_ubertrampoline`, after `jit_announce(...)` and before the `compare_and_swap` that publishes it:

```cpp
#if defined(ARCH_ARM64)
		// Other SPU threads can enter this as soon as it is published.
		jit_flush_icache(wxptr, raw - wxptr);
#endif
```

2. `make_branch_patchpoint`, replacing the `ISB` / `DSB ISH` pair:

```cpp
	jit_flush_icache(patch_fn, raw - patch_fn);
```

3. `tr_all`: make the consumer synchronise too. Replace the indexed load with:

```cpp
c.add(a64::x4, a64::x4, a64::x3, arm::lsl(3));
c.ldar(a64::x4, arm::Mem(a64::x4));
c.isb(Imm(a64::Predicate::ISB::kSY));
c.br(a64::x4);
```

`tr_all` runs on dispatch misses, not on every block, but the `isb` still has a cost. Measure it. If it shows up, keep items 1 and 2 and move the `isb` to the first entry after a dispatcher change.

4. Replace the remaining bare `ISB; DSB ISH` pairs with `jit_flush_icache` where the written range is known, and delete them where nothing was written.

**Checked and fine:** patching an existing patchpoint in `dispatch` and `branch` rewrites the same two instructions and changes only the 8-byte address beside them. That address is read as data, so it needs no flush.

**Commit.** `spu/arm64: flush the instruction cache before publishing trampolines`

### XII-19 — PPU far-jump stubs return into the sentinel — VERIFIED path

**What is wrong.** When a patch redirects a function (`ppu_form_branch_to_code`), the symbol `__0xADDR` resolves to a stub from `ppu_far_jumps_t::gen_jump`. The stub does a plain `br` to `ppu_far_jump`, which sets `ppu.cia` and returns. A direct caller then hits its `brk`.

The faux list is meant to prevent this, but has three gaps:
- Only calloc patches register their addresses. `jump`, `jump_link` and `jump_func` patches do not.
- The list holds absolute addresses, while function names in relocatable modules use `address - base`. *(Read in code; not tested.)*
- The object cache key does not include the list, so a caller compiled before a patch was enabled may be reused with its sentinel. *(Reasoned.)*

**Exact change.** Fix the stub, not the list. That closes all three gaps, including for objects already cached. In `gen_jump`, ARM64 branch:

```cpp
if (g_cfg.core.ppu_decoder == ppu_decoder_type::llvm)
{
	c.mov(args[0], a64::x20);

	// ppu_far_jump returns after updating CIA.  Return to the gateway, which
	// resumes at the new CIA, and not to the one-way-call trap in the caller.
	c.ldr(a64::x30, arm::Mem(a64::x20, ::offset32(&ppu_thread::hv_ctx)));
}
```

This is the address the pass itself loads for exempt callees, so both paths end the same way.

**Commit.** `ppu/arm64: return to the gateway from far-jump stubs`

### XII-20 — SPU Giga mode real functions — VERIFIED path

In Giga mode, `__spu-fx…` functions return normally to their caller. The pass treats every GHC callee as one-way. A tail call into one gets the sentinel, and a function that itself makes calls has X30 replaced by the gateway address, so it would return to the wrong place without trapping.

The default block size is Safe, so few users reach this. **Fix:** on ARM64, do not create real functions (treat `good` as false) until §14.3 gives them a calling convention that saves X30. Log it once.

### XII-21 — The fault handler rejects register-offset accesses — VERIFIED

`decode_a64_mem_inst` in `Utilities/Thread.cpp` accepts the immediate forms only. The recompiler also emits `str w9, [x22, x8]`. An MMIO store in that form stops emulation with "unsupported opcode". This is the second half of [#19936](https://github.com/RPCS3/rpcs3/issues/19936) (Prototype 2). The first half, reserved memory being writable, appears fixed here because `memory_reserve` now uses `PROT_NONE`.

```cpp
// LDUR/STUR and LDR/STR (register) share the size and opc fields, and the
// address comes from the fault, so the offset itself is not needed.
if ((inst & 0x3B200C00u) == 0x38000000u || (inst & 0x3B200C00u) == 0x38200800u)
```

### XII-22 — LLVM cannot compile some SPU blocks

[#19801](https://github.com/RPCS3/rpcs3/issues/19801). RPCS3 retries without `TBL2`/`TBX2`, but some blocks still fail. A maintainer says it needs an LLVM change. `ghccc` functions have no normal frame, which may be why LLVM has no emergency spill slot; if so, §14.3 would fix it. **That is a hypothesis.** Test it on a failing block's IR with `llc` before relying on it.

### XII-23 — Correction: 128-byte padding

`CPU-NATIVE-REVIEW.md` §3.4 said that 64-byte spacing causes false sharing on Apple silicon because `hw.cachelinesize` is 128. On the M5 Pro this is **not** what happens: two threads writing 64 bytes apart ran exactly as fast as 128, 256 or 512 bytes apart (§14.1). A published M5 test found the same.

The 128-byte reservation stride already in the tree is harmless, so leave it. Do not extend the padding elsewhere without a measurement on that chip. M1 to M4 and A18 Pro were not tested.

### XII-24 — The PPU cache fingerprint omits the AArch64 pass — VERIFIED

`PPU_TRANSLATOR_FP` in `rpcs3/Emu/CMakeLists.txt` hashes `PPUTranslator` and `CPUTranslator` only. `GHC_frame_preservation_pass` also changes emitted code, so an edit to it leaves old PPU objects in use. Add `CPU/Backends/AArch64/AArch64JIT.cpp` and `.h` to the list. Do this before §14.3.

---

## 14. CPU roadmap: what is still needed for state-of-the-art Apple silicon support

### 14.1 Measurements made for this section

M5 Pro, macOS 27.3.1, best of several runs, standalone programs outside RPCS3. They show costs of the mechanism, **not** expected FPS gains.

| Probe | Result |
|---|---|
| Two threads, atomic add, 8 bytes apart | 16.99 ns per operation |
| Same, 64 / 128 / 256 / 512 bytes apart | 2.45 / 2.45 / 2.46 / 2.45 ns |
| Chain of 64 blocks linked with `b` | 0.36 ns per link |
| Same chain linked with `bl` (what RPCS3 emits) | 0.48 ns per link |
| 64 links, then return through 16 C frames, using `b` | 54 ns |
| Same, using `bl` | 166 ns |
| `preserve_none` + `musttail`, Apple clang 21 | Emits a real `b`, and saves and restores X30 around an external call |

The fifth and sixth rows are the important ones. Each `bl` pushes a return address that is never used. After a chain of blocks the return predictor holds only useless entries, so the C++ code that runs next mispredicts its returns.

### 14.2 Stage C0 — Correct

XII-17, XII-18, XII-19 and XII-21, in that order. They are small and independent. XII-17 to XII-19 are also good upstream PRs, because upstream has the same bugs and an open, reproducible issue.

**Tests to add:**

| Test | Covers |
|---|---|
| A GHC function calls a trampoline whose C++ target returns; control reaches the gateway | XII-17 |
| The same through a far-jump stub | XII-19 |
| Threads run new trampolines while another thread builds them, with an empty cache | XII-18 |
| Decode every load/store form the recompiler emits | XII-21 |

Then clear the open ARM issues that are not graphics. The list below is from GitHub on 2026-12-27:

| Issue | Status here |
|---|---|
| [#20216](https://github.com/RPCS3/rpcs3/issues/20216) SPU crashes with an empty cache (GTA V, MW2, VSH) | XII-17 and XII-18 |
| [#19936](https://github.com/RPCS3/rpcs3/issues/19936) Prototype 2 hangs at boot | XII-21; verify part one |
| [#19801](https://github.com/RPCS3/rpcs3/issues/19801) LLVM spill failure | XII-22 |
| [#20196](https://github.com/RPCS3/rpcs3/issues/20196) GTA V random freeze, SPUs spinning in DMA | Unknown. Re-test after C0, then sample |
| [#20164](https://github.com/RPCS3/rpcs3/issues/20164) GTA V crash in the audio thread | Also happens on the x86 build, so not ARM-specific |
| [#16484](https://github.com/RPCS3/rpcs3/issues/16484) List of games broken on ARM64 only | Use it as the regression set |

### 14.3 Stage C1 — Replace `ghccc` with `preserve_none` on AArch64

**This is the main structural recommendation.** The sentinel, the frame-preservation pass, the faux list and the fixed 64 KB scratch area all exist because LLVM's `ghccc` on AArch64 has no tail calls and saves nothing. LLVM's `preserve_none` was added for this kind of use.

| | `ghccc` now | `preserve_none` |
|---|---|---|
| Block to block | `bl` + `brk` | `b` |
| Return predictor | Polluted on every link | Untouched |
| X30 across an external call | Lost, then reloaded by our pass | Saved by the compiler |
| Large frames | Shared scratch area that can overflow ([#19939](https://github.com/RPCS3/rpcs3/issues/19939)) | A normal frame, released before the tail call |
| A callee that returns | Trap | A normal return |
| Bugs like XII-17, 19 and 20 | Possible | Removed by design |

**Costs and risks.**
- The argument registers differ. The first argument is in X20, not X19, so every hand-written gateway, trampoline and stub must change together.
- A function that calls C++ now saves and restores X29 and X30. That is a small cost on blocks that already make a call.
- `musttail` needs matching signatures. PPU blocks share one. SPU chunks that return a value do not match void ones and need checking.
- All cached objects become invalid.

**Steps.**
1. Compile saved IR from one PPU module and one SPU block both ways with `llc`. Compare code size, and check whether the XII-22 failure disappears.
2. Put the convention and the register map behind one definition. x86-64 keeps `ghccc`.
3. Convert PPU first: gateway, escape, far-jump stub, fallback, symbol resolver.
4. Convert SPU: gateway, trampolines, ubertrampoline, patchpoints.
5. Run old and new side by side behind a development flag until the C0 tests and the #16484 list agree.
6. Delete the pass, the faux list and the sentinel for this path.

**Stop if** step 1 shows larger code with no gain in the hot blocks, or LLVM fails on blocks that compile today.

### 14.4 Stage C2 — PPU code shape

This is the largest known PPU cost and has not changed: each basic block is its own function, and guest registers are written back at each boundary.

| ID | Work | State |
|---|---|---|
| C2-1 | Histogram of executed region length | Missing. **It decides whether C2-2 is worth doing** |
| C2-2 | Loop-first regions with real control flow and registers kept across edges | The scan and its tests exist, but it is built only with `RPCS3_CPU_NATIVE_TIER` and the translator does not use it |
| C2-3 | Pack condition-register fields and delay the flags | Not started |
| C2-4 | Indirect-branch target cache | On `cpu-native-p1` only. Add a hit counter before merging |
| C2-5 | `STVLX`/`STVRX` as merge-stores | Decide with CPU-17; the test file is missing from this checkout |

C1 should come first. It changes how blocks are linked, and C2 builds on that.

### 14.5 Stage C3 — SPU code

SPU code quality on NEON is already good: upstream has dot-product, I8MM and native shuffle lowering. What is left:

1. The `TBL2` compile failure (XII-22).
2. **Mega and Giga block sizes** on ARM64. Giga depends on C1. Both should be tested on the #16484 list before being recommended to anyone.
3. **SPU cache build.** Compile in the background at utility QoS, and make sure the first run is as stable as a warm one. The current crash reports are nearly all first-run.
4. **Do not use SME.** It is usable from user space, but streaming mode does not fit 128-bit SPU registers. Apple cores have no ordinary SVE.

### 14.6 Stage C4 — Guest memory

| ID | Work | State |
|---|---|---|
| C4-1 | Rewrite a faulting access in place after repeated faults | The 4-byte patch helper and tests exist (`jit_patch.h`); nothing uses it |
| C4-2 | Drop `volatile` from ordinary guest RAM accesses | On `cpu-native-p1`, off by default; needs C4-1 |
| C4-3 | Per-page code invalidation in place of whole modules | The page index is built only with `RPCS3_CPU_NATIVE_TIER`; nothing in the default build uses it |
| C4-4 | One owner for page protection, shared with the GPU | §7.2 |

C4-1 must follow XII-18's rules. Replacing one instruction is only safe without stopping other threads when both old and new are on Arm's list of safely modifiable instructions. **A load or store is not on that list**, so the site must be quiet before it is patched.

### 14.7 Stages C5 and C6 — Scheduling, waits and code generation

**C5. Scheduling and waits**

- **Done:** real-time priority 99 is gone; threads use QoS classes. Game Mode keys are in the plist.
- **C5-1. Assign roles.** Every thread starts at user-interactive today. Compile workers, cache writers and logging should start at utility. Apple's guidance is to reserve the top classes for work the user is waiting on.
- **C5-2. Do not assume "P and E".** M5 Pro has 6 "Super" and 12 "Performance" cores, and no efficiency cores. A18 Pro has 2 and 4. Take worker counts from `hw.perflevel*`, never from names or the total.
- **C5-3. Replace fixed thread-count tests** such as `get_thread_count() >= 12` in `SPUThread.cpp`. They were tuned for x86 with SMT.
- **C5-4. Waits.** Spin briefly with `isb`, then park on `os_sync_wait_on_address`. Published figures put a park and wake round trip near 3 µs. Audit the wait loops in `SPUThread.cpp` and `PPUThread.cpp` against that. Avoid `wfe`: earlier local measurement on the A18 Pro found that it does not park.
- **C5-5. `os_workgroup`** for frame-deadline threads (CPU-16): research only.

**C6. Code generation**

- **Scheduling model.** LLVM still schedules every Apple chip, `apple-m5` included, with the 2014 Cyclone model. A Firestorm model has been proposed ([LLVM #229641](https://github.com/llvm/llvm-project/pull/229641), draft in October 2026). Test it with C2-1's hot blocks before carrying a patch. Expect a small gain.
- **Floating point.** Default-NaN mode has landed, subject to XII-3. `FEAT_AFP` and `FEAT_RPRES` could simplify SPU float handling, but LLVM assumes normal IEEE behaviour, so this stays research.
- **PGO** for the emulator's own C++: the option exists; confirm that release builds use it.

### 14.8 Stage C7 — Platform and release

- **C7-1. Hardened Runtime.** Notarisation requires it, and Apple documents that a hardened app with the JIT entitlement can create only **one** `MAP_JIT` region. RPCS3 reserves JIT memory from more than one place (`JITASM.cpp` and each LLVM memory manager in `JITLLVM.cpp`), so these must be merged into a single reservation before notarisation can work.
- **C7-2. Rosetta.** macOS 27 is the last version with full Rosetta support. From macOS 28, only certain older games keep it. The x86 build stops being a fallback for ARM bugs, so every entry on the #16484 list needs a native fix.
- **C7-3. Test machines.** Results from an M5 Pro do not carry over to a 2+4 core A18 Pro with 8 GB. Use both.

### 14.9 Not worth doing

- SME or SVE code generation for SPU.
- More 128-byte padding without a measurement (XII-23).
- `wfe`-based locks.
- A hand-written JIT backend in place of LLVM. The problems above are in linking and code shape, not in LLVM's instruction selection.

---

## 15. What "state of the art" means here

These are proposed targets, not predictions. Agree on them before starting G2 or C2, so that results decide what is kept.

| Area | Target | Measured by |
|---|---|---|
| Correctness | No image difference from the reference on the replay set; scribble test clean | G1-2, G1-3 |
| Stability | Every #16484 title behaves as the x86 build does; 20 empty-cache starts without a crash | C0 tests |
| GPU | At least as fast as both MoltenVK and KosmicKrisp on every replayed capture | G1-4 |
| Frame time | Demon's Souls holds 30 fps on the A18 Pro, with 1% lows within 10% of the average | G1-6 |
| Stutter | No visible compile stall on a second run | §12.6 |
| Memory | No swapping or pressure events in a one-hour session on 8 GB | G1-6 |
| CPU | Each C1–C4 change shows a repeatable gain in one title and a loss in none | CPU-19 protocol |

**Measurement rules:** two machines (A18 Pro or a base M chip, and a Pro or Max); one PPU-heavy, one SPU-heavy and one RSX-heavy title; the same cache state; at least three runs; report the median and the spread.

---

## 16. Patch plan

| # | Change | Findings | Branch |
|---|---|---|---|
| 1 | X30 reload in the SPU trampolines | XII-17 | both, upstream |
| 2 | Cache flush before publishing SPU trampolines | XII-18 | both, upstream |
| 3 | X30 reload in the PPU far-jump stub | XII-19 | both, upstream |
| 4 | Remove zero-copy vertex views | XII-1 | both |
| 5 | Snapshot surface loads | XII-2 | both |
| 6 | Veto the NaN scope and add the test | XII-3 | both |
| 7 | Release pages through the cache; add the tests | XII-4 | both |
| 8 | Register-offset MMIO decode; no real SPU functions on ARM64; cache fingerprint | XII-21, XII-20, XII-24 | both |
| 9 | **Cut a release. Run the Demon's Souls route on the A18 Pro, with an empty and a warm cache** | G1-6, G1-7 | release |
| 10 | Fullscreen recovery; fault severity helper | XII-5, XII-10 | dev |
| 11 | Flip-rate pacing and the vsync-off rate | XII-8, XII-9 | dev |
| 12 | Interpreter archive; body retry | XII-6, XII-7 | dev |
| 13 | Policy reset, index import, settings migration, clean-up | XII-11 to XII-16 | dev |
| 14 | GPU timestamps, pass-break counters, region histogram | G1-1, G2-1, C2-1 | dev |
| 15 | Capture replay with the scribble test; three-way comparison | G1-2 to G1-5 | dev |
| 16 | `preserve_none` experiment, then PPU, then SPU | §14.3 | dev |
| 17 | Page protection table | §7.2, C4-4 | dev |
| 18 | Pass reduction, in the order the counters show | §12.4 | dev |
| 19 | Two-tier pipelines | §7.3 | dev |
| 20 | Snapshot streams, if step 9 shows that the copy matters | §7.1 | dev |
| 21 | PPU regions, if step 14 shows long enough regions | §14.4 | dev |
| 22 | Fault-site patching and non-volatile accesses | §14.6 | dev |
| 23 | Release engineering, including the single JIT region | §12.8, C7-1 | release |

Steps 1–8 are independent and can land in any order. Steps 14 and 15 come before 17–22, because those are the changes most likely to break something without anyone noticing.

GPU work (17–20) and CPU work (16, 21, 22) can proceed in parallel. They meet only at the page protection table.

---

## 17. Sources for §12–§15

- Apple: [Porting just-in-time compilers to Apple silicon](https://developer.apple.com/documentation/apple-silicon/porting-just-in-time-compilers-to-apple-silicon), [Tuning your code's performance for Apple silicon](https://developer.apple.com/documentation/apple-silicon/tuning-your-code-s-performance-for-apple-silicon), [Tune CPU job scheduling for Apple silicon games](https://developer.apple.com/videos/play/tech-talks/110147/), [Rosetta support](https://support.apple.com/en-us/102527), [Explore Metal 4 games](https://developer.apple.com/videos/play/wwdc2025/254/), [Metal 4 synchronization guide](https://github.com/apple/game-porting-toolkit/blob/main/game-porting-skills/skills/managing-metal4-synchronization/SKILL.md), macOS 27.3 SDK headers.
- Arm Architecture Reference Manual (DDI 0487), B2.2.5 "Concurrent modification and execution of instructions" and K11.5.2.
- LLVM: [`ghccc` tail calls on AArch64](https://discourse.llvm.org/t/ghc-calling-convention-and-musttail-on-aarch64/76308), [`ghccc` loses X30, #70577](https://github.com/llvm/llvm-project/issues/70577), [`preserve_none` for AArch64, #91046](https://github.com/llvm/llvm-project/pull/91046), [`apple-m5`, #171187](https://github.com/llvm/llvm-project/pull/171187).
- M5: [m5-uarch measurements](https://github.com/useless-husband/m5-uarch), [false-sharing test](https://skoredin.pro/blog/golang/cpu-cache-friendly-go).
- KosmicKrisp: [LunarG at XDC 2026](https://www.lunarg.com/lunarg-at-xdc-2026-kosmickrisp-update/), [Phoronix on MoltenVK's deprecation](https://www.phoronix.com/news/Vulkan-Macs-Go-KosmicKrisp).
- **Not read:** Apple's Silicon CPU Optimization Guide. Version 5.0 (October 2026) covers M5 and A19, but needs a signed-in developer account. Read it before tuning C5 or C6.
