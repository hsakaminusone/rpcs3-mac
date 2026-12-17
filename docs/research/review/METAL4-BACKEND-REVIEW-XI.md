# Metal 4 backend — Review XI

**Scope.** The 11 commits `ad55d8aed..f854273ab` on `metal4-dev`, plus a fresh end-to-end trace of the backend at `f854273ab` (frame, draw, sync, readback, ZCULL, present, memory, recovery) and the non-Metal changes that ship with it (PPU default-NaN, SPU topology, macOS fullscreen). `release/metal4` was checked at `a8d482a98`.

**Method.** Static only: source reading, `git log`/`git show`, `rg`. Nothing was built or run. The last measured performance is still the 2026-12-06 run in Review VI §15.9.

**Labels.** **VERIFIED** means the line-level behaviour was read and traced to its consequence. **REASONED** means the conclusion follows from the code, but whether it happens in practice depends on timing or device behaviour that was not observed.

**How to read.** §0 is the verdict and fix order. §1 lists what was checked and is correct. §2–§4 are findings by severity, each with an exact fix. §5 covers performance, §6 hacks and workarounds, §7 tests to add, §8 the workflow map, §9 the source ledger. §10 collects all the patches in one place, in fix order. §11 lists which `metal4-dev` changes could go upstream to RPCS3 as pull requests. §12 lists the major work still pending for the backend.

---

## 0. Summary

**Verdict: not production-ready yet. It is close.** The three blockers from the last review are fixed or almost fixed: feedback confirmation, PPU stop, and lookup miss. The new commits are mostly sound. However, three of them introduce regressions that a release must not carry:

1. **XI-1.** `dfaa8bfe0` puts two `sysctlbyname` calls on the SPU MFC hot path, once per MFC command.
2. **XI-2.** The present recorder's dropped-commit ledger never releases a drop. One present-queue fault turns the record queue into an unbounded leak, and that bug is already on `release/metal4`.
3. **XI-3.** The SPU concurrency default underflows on 4-performance-core machines (A18 Pro, M1–M3 base), and the formula serialises SPU work there.

Two more are correctness bugs with a small blast radius:

4. **XI-4.** `PPUTranslator.cpp:70` still uses `IsStopped()` without `true`, which was the B3 remainder from Review X.
5. **XI-5.** `be8a24a0e` applies the ARM default-NaN scope to `VNMSUBFP`, whose final negation flips the sign of a canonical NaN.

There is one user-visible UX bug:

6. **XI-6.** `06fb4f5e8`: the macOS fullscreen toggle ignores its argument, so `set_fullscreen(true)` exits fullscreen when already fullscreen.

**Fix order:** XI-1 → XI-2 → XI-3 → XI-4 → XI-5 → XI-6, then the Medium items (XI-7 overflow, XI-8 ZCULL), then the Lows. XI-1 to XI-5 are each under 40 lines. XI-2 and XI-4 must also go to `release/metal4`.

**Device note (A18 Pro, 2 P + 4 E cores, 8 GB).**
- XI-3 hits this device directly. `perf_cores - 3` wraps to 0xFFFFFFFF, and the `max(1, …)` then clamps the limit to 6. That is harmless by accident, but the intent was wrong.
- On a 4 P-core Mac the limit becomes **1**, which serialises every SPU-heavy title.
- XI-1 costs more on the E-core-heavy A18 than on the M5 Pro.
- Re-run the 212 s DeS route (Review VI §15.9) once XI-1 to XI-3 are in. The target is 30 fps through the exposure scene.

| ID | Severity | Area | Commit | On release? |
|---|---|---|---|---|
| XI-1 | High | SPU MFC hot path sysctl | `dfaa8bfe0` | no |
| XI-2 | High | Present-recorder drop pin leak | `5e15495ae` | **yes** |
| XI-3 | High | SPU concurrency underflow / policy | `dfaa8bfe0` | no |
| XI-4 | High | PPU translator stop check | `806cee4d4` (incomplete) | **yes** |
| XI-5 | High | VNMSUBFP under default-NaN | `be8a24a0e` | no |
| XI-6 | Medium | macOS fullscreen toggle | `06fb4f5e8` | no |
| XI-7 | Medium | Feedback overflow masks faults, loses watermark | `5e15495ae` | yes |
| XI-8 | Medium | ZCULL `query_ready` lies; result blocks | `5e15495ae` | yes |
| XI-9 | Low | Ledger bands vs `can_allocate` | `f9d87fe27` | no |
| XI-10 | Low | Ring shrink allocates before free under reclaim | `f9d87fe27` | no |
| XI-11 | Low | Clip-distance option: stale comment, no cost warning | `c6797df8c` | no |
| XI-12 | Low | `valid_plane` compares texels to bytes | `f854273ab` | no |
| XI-13 | Low | `f7765a374` fault-frame wording / dev-only reach | `f7765a374` | n/a |

---

## 1. Verified correct

These were traced and are right. Do not touch them while fixing the rest.

- **Feedback confirmation (`5e15495ae`), scene recorder.**
  - `open_record` is called for every commit (`commit_slot` :5345).
  - `confirm_record` runs on success (:6011, :6047) and on label sync (:5012, :5028).
  - `prune_records` requires `confirmed && completion <= signaled && completion < pin`.
  - `await_confirmation` (:2894) drains feedback before giving up at 2 s.
  - Readbacks (`MTLTextureCache.cpp` ~1490–1545) and ZCULL results (`MTLZCULL.cpp` :405) wait for confirmation before trusting data. This closes the "completion event races the fault record" hole from Review X.
- **Label replay.** `note_dropped` (:2975) replays the labels of every dropped commit (`replay_dropped_labels` :3003), so a semaphore release in a dropped commit still reaches the guest.
- **`ed024c52a` lookup miss.** `guest_buffer_for` (~1065–1105) no longer caches a miss for a range whose mapping is still pending in `process_pending_mappings`. The `remap` flag is honoured.
- **`6af280ade` index key.** The index-upload cache key now includes the index type and base, so 16- and 32-bit views of the same range no longer collide.
- **`f9d87fe27` memory ledger accounting.**
  - Each `new_buffer`/`new_texture` charge (`MTLResourceManager.cpp` 691/701/773/858/952/964/1003/1024/1193/1454) has a matching release in `retire`.
  - The ledger is reset with the device (`MTLDevice.cpp` :465).
  - The bands are monotonic. The naming issue is XI-9.
- **`f854273ab` compute bounds.** `MTLComputeBounds.h` guards each grid against overflow and an empty dispatch. Callers check the result before encoding. XI-12 is a precision nit, not a hole.
- **`c6797df8c` clip emulation keying.** The option is part of `code_generation_key` (`c%u`), so a toggle cannot reuse a stale pipeline. Regular pipelines use locations 16 and 18, and the interpreter uses 17 and 18. Those don't collide with the guest varyings.
- **`806cee4d4` PPU stop.** `PPUThread.cpp:4818` correctly uses `IsStopped(true)`. Only the translator site was missed (XI-4).
- Everything listed as verified in Review X still holds at `f854273ab`: present tickets, fingerprints, depth fixes, queue epochs and `adopt_queue`.

---

## 2. High

### XI-1 — `sysctlbyname` twice per SPU MFC command — VERIFIED

**What is wrong.** `concurrent_execution_watchdog` is constructed on the stack in `spu_thread::process_mfc_cmd()` (`SPUThread.cpp` :4562) for every MFC command. When `preferred_spu_threads` is 0 (the default), its constructor (:623–640) calls `utils::get_performance_core_count()`. On Apple, that function (`util/sysinfo.cpp` :1178) runs two `sysctlbyname` syscalls with no caching.

**Why it matters.** The SPU MFC path is one of the hottest paths in the emulator, running millions of times a second in SPU-heavy titles. A syscall costs on the order of a microsecond, which turns the MFC path from nanoseconds into microseconds. Demon's Souls is SPU-bound in its heavy scenes.

**Exact change.** Cache the topology once in `sysinfo.cpp`, and compute the SPU default once (folded into XI-3's fix):

```cpp
// util/sysinfo.cpp
namespace
{
	struct core_topology
	{
		u32 performance = 0;
		u32 efficiency = 0;
	};

	const core_topology& get_core_topology()
	{
		static const core_topology s_topology = []
		{
			core_topology result{};
#ifdef __APPLE__
			u32 levels = 0;
			usz size = sizeof(levels);

			if (sysctlbyname("hw.nperflevels", &levels, &size, nullptr, 0) != 0 || levels < 2)
			{
				return result;
			}

			size = sizeof(result.performance);
			if (sysctlbyname("hw.perflevel0.physicalcpu", &result.performance, &size, nullptr, 0) != 0)
			{
				return core_topology{};
			}

			size = sizeof(result.efficiency);
			if (sysctlbyname("hw.perflevel1.physicalcpu", &result.efficiency, &size, nullptr, 0) != 0)
			{
				return core_topology{};
			}
#endif
			return result;
		}();

		return s_topology;
	}
}

u32 utils::get_performance_core_count()
{
	return get_core_topology().performance;
}

u32 utils::get_efficiency_core_count()
{
	return get_core_topology().efficiency;
}
```

Keep whatever validity checks the current bodies have (for example, returning 0 on homogeneous hosts). The point is that the syscalls run exactly once per process.

**How to check.** `rg -n "sysctlbyname" rpcs3/util/sysinfo.cpp` shows the calls only inside the one-time lambda. A `dtruss`/Instruments syscall trace of an SPU title shows no `sysctl` storm.

**Commit message.** `util: cache Apple core topology instead of querying sysctl on every call`

---

### XI-2 — Present recorder: one drop pins the record ledger forever — VERIFIED

**What is wrong.**
- `note_dropped` (:2975) pushes every dropped completion into `m_unconsumed_drops`.
- `prune_records` (:2801) refuses to pop any record at or above the earliest unconsumed drop.
- Drops are consumed only by the hang-recovery path for the scene recorder, through `invalidate_dropped_commit_writes` (`MTLGSRender.cpp` :104).
- The present recorder's fault handling (`MTLGSRender.cpp` ~1121–1150) only logs a hang, so a present-queue drop is never consumed.

After one present fault, every later present commit opens a record (`commit_slot` :5345) that is never pruned. That is an unbounded `std::deque` growth at roughly 60–120 records a second, plus a linear scan in `confirm_record`'s fallback path.

A second path hits both recorders. If a drop's record has already been pruned (completion below `m_record_horizon`, which happens after an overflow watermark confirmed it), the pin sits below the horizon, and every live record is blocked.

**Why it matters.** It is a slow memory and CPU leak triggered by a single transient fault on the present queue, which is exactly the kind of event that happens on an 8 GB device under pressure. The bug is already on `release/metal4`.

**Exact change.** A drop needs to pin the ledger only when recovery has something to undo, meaning the dropped commit wrote guest-visible surfaces. When the record is already gone, the writes are unknown, so owe a full invalidation instead of pinning.

```cpp
// MTLCommandRecorder.h, private:
		// A drop whose record was already pruned: its writes are unknown, so the
		// next hang recovery must invalidate everything instead of a range list.
		bool m_full_invalidation_owed = false;
```

```cpp
// MTLCommandRecorder.cpp, note_dropped()
	void command_recorder::note_dropped(u64 completion)
	{
		if (!completion)
		{
			return;
		}

		const auto found = std::find_if(m_commit_records.begin(), m_commit_records.end(),
			[&](const commit_record& record) { return record.completion == completion; });

		// Only a drop that lost surface writes has anything for recovery to
		// undo; pinning on the others would keep every later record alive on a
		// recorder (present) whose drops are never consumed.  A pruned record's
		// writes are unknown, so it owes a full invalidation instead of a pin
		// that would sit below the horizon and block every live record.
		if (found == m_commit_records.end())
		{
			if (completion < m_record_horizon)
			{
				m_full_invalidation_owed = true;
			}
		}
		else if (!found->writes.empty())
		{
			const auto at = std::lower_bound(m_unconsumed_drops.begin(), m_unconsumed_drops.end(), completion);

			if (at == m_unconsumed_drops.end() || *at != completion)
			{
				m_unconsumed_drops.insert(at, completion);
			}
		}

		m_drop_history.push_back(completion);

		if (m_drop_history.size() > drop_history_capacity)
		{
			m_drop_history.pop_front();
		}

		// (existing label-replay comment)
		replay_dropped_labels(completion);
	}
```

The drop history and the label replay are unchanged. The changes are (a) the `writes.empty()` gate on the pin and (b) the pruned-record case setting a flag instead of pinning.

In the function that hands ranges to `invalidate_dropped_commit_writes`, which is the `ranges_to_invalidate` producer:

```cpp
		if (std::exchange(m_full_invalidation_owed, false))
		{
			m_unconsumed_drops.clear();
			prune_records();
			return std::nullopt; // caller invalidates every surface
		}
```

`adopt_queue` (:3669) also sets `m_full_invalidation_owed = false` alongside clearing the records and drops.

**Why this is safe for the scene recorder.** A dropped commit without surface writes produced no guest-visible surface data, and its labels are replayed. Later commits therefore read correct inputs, and none of their writes needs invalidating because of it.

**How to check.**
- Unit test (§7, T-2): inject a fault on a commit with no writes, then commit 1,000 more, and assert that the record count stays bounded.
- Inject a fault on a commit with writes, and assert that the pin is held until `take_*` consumes it.
- Inject a drop below the horizon, and assert that the next recovery returns `nullopt`.

**Commit message.** `rsx/metal4: pin the commit ledger only for drops that lost surface writes`

---

### XI-3 — SPU concurrency default underflows and serialises small Macs — VERIFIED

**What is wrong.** At `SPUThread.cpp` :636:

```cpp
max_concurrent_instructions = std::min<u32>(6, std::max<u32>(1, perf_cores - 3));
```

- With `perf_cores` = 2 (A18 Pro), `perf_cores - 3` wraps to `0xFFFFFFFF`. `max(1, …)` keeps the huge value and `min(6, …)` returns 6. The behaviour is accidentally reasonable, but the code is wrong.
- With `perf_cores` = 3, the result is 1.
- With `perf_cores` = 4 (M1, M2, M3 base), the result is **1**. Only one SPU may be in the guarded section at a time, which serialises SPU work on the machines that need parallelism most.
- The policy ("leave 3 P-cores for PPU, RSX and the main thread") was never measured, and it applies to all Apple hosts by default.

**Exact change.** Compute the value once, with safe arithmetic. Apply a limit only where it still allows meaningful parallelism, and otherwise keep the upstream behaviour (0 = unlimited):

```cpp
// SPUThread.cpp, file scope near the watchdog
static u32 auto_spu_concurrency_limit()
{
	static const u32 s_limit = []() -> u32
	{
		const u32 perf = utils::get_performance_core_count();

		// Three performance cores stay with the PPU, RSX and the main thread.
		// Below four spare cores a limit only serialises SPU work, so leave it off.
		if (perf < 7)
		{
			return 0;
		}

		return std::min<u32>(6, perf - 3);
	}();

	return s_limit;
}
```

```cpp
// in concurrent_execution_watchdog's constructor, replacing :633–637
			if (!max_concurrent_instructions)
			{
				max_concurrent_instructions = auto_spu_concurrency_limit();
			}
```

Note that 0 must keep meaning "no limit" after this block. Check that the code that follows treats 0 the same way the upstream code does. If it doesn't, return early when the limit is 0.

**How to check.** A table test for the lambda: inputs 0, 2, 3, 4, 6, 7, 10, 12 should give 0, 0, 0, 0, 0, 4, 6, 6. Then measure DeS heavy scenes on the A18 Pro and on a 4P Mac with the limit set to 0 versus the formula, before keeping any Apple-specific default.

**Commit message.** `spu: fix Apple concurrency default underflow and compute it once`

---

### XI-4 — `PPUTranslator.cpp:70` still checks `IsStopped()` without `true` — VERIFIED

**What is wrong.** `806cee4d4` fixed `PPUThread.cpp:4818` to `IsStopped(true)` but left `PPUTranslator.cpp:70` as `if (!Emu.IsStopped())`. Without `true`, `IsStopped()` is false while the emulator is stopping. The translator therefore keeps doing per-game configuration work, reading `g_cfg` and the game state, during shutdown and in the offline cache build. That is exactly the race B3 was about.

**Exact change.**

```cpp
// PPUTranslator.cpp:70
	if (!Emu.IsStopped(true))
```

**How to check.** `rg -n "IsStopped\(\)" rpcs3/Emu/Cell/PPUTranslator.cpp` returns nothing.

**Commit message.** `ppu: use IsStopped(true) in the translator constructor too`

---

### XI-5 — `VNMSUBFP` is in the default-NaN scope but negates its result — VERIFIED

**What is wrong.**
- `be8a24a0e` sets `FPCR.DN` around blocks whose vector FP instructions are on an allow-list (`PPUTranslator.cpp` :245, scope decided at :282, `InsertDefaultNanScope` :383). Under DN, arithmetic produces the canonical NaN `0x7FC00000`, which matches PPC.
- `VNMSUBFP` (:1856) computes `-(a*c - b)` as `-fmuladd(a, c, -b)` (:1881).
- `FNEG` is not an arithmetic operation, and DN does not apply to it. It flips the sign bit of whatever NaN the FMA produced.
- The result is therefore `0xFFC00000`, but PPC `vnmsubfp` returns the canonical QNaN `0x7FC00000`.
- Without the scope, `VecHandleResult` (:642) canonicalises after the negation. With the scope, that fixup is skipped because the block is assumed to be DN-correct.

**Exact change.** Remove `VNMSUBFP` from the allow-list so it keeps the explicit fixup:

```cpp
// PPUTranslator.cpp ~245: delete this line
				handler == &PPUTranslator::VNMSUBFP ||
```

Audit the rest of the list for any instruction whose last operation is a sign or bit operation (negate, abs, select of a NaN input). Those cannot rely on DN either.

**How to check.** Add a `VNMSUBFP` case to `tests/test_ppu_default_nan.cpp` with a NaN-producing input such as `inf*0`. The expected lane is `0x7FC00000`.

**Commit message.** `ppu: keep VNMSUBFP out of the default-NaN scope`

---

## 3. Medium

### XI-6 — macOS fullscreen ignores the requested state — VERIFIED

**What is wrong.**
- `gs_frame::set_fullscreen(bool)` (`gs_frame.cpp` :461) calls `rpcs3_gs_frame_toggle_fullscreen` (`gs_frame_mac.mm` :13), which calls `toggleFullScreen:` regardless of the argument.
- `set_fullscreen(true)` while already fullscreen exits fullscreen. Two callers can request a state that is already current: the toggle handler (:498), which decides from `is_fullscreen_window()`, and `show()`'s start-fullscreen path (:765).
- A second request during the ~0.5 s native transition is lost or inverted, because `is_fullscreen_window()` (:449) reads the pre-transition state.
- At start-up the window may not be visible yet, and `toggleFullScreen:` on a non-visible window is ignored.

**Exact change.** Make the native call idempotent, and coalesce requests made during a transition.

```objc
// gs_frame_mac.mm
// Returns -1 when the window cannot take the request (caller falls back to Qt),
// 0 when already in the requested state, 1 when a transition was started.
extern "C" int rpcs3_gs_frame_set_fullscreen(void* view, bool fullscreen)
{
	NSView* ns_view = static_cast<NSView*>(view);
	NSWindow* window = ns_view ? [ns_view window] : nil;

	if (!window || ![window isVisible])
	{
		return -1;
	}

	const bool is_fullscreen = ([window styleMask] & NSWindowStyleMaskFullScreen) != 0;

	if (is_fullscreen == fullscreen)
	{
		return 0;
	}

	[window setCollectionBehavior:[window collectionBehavior] | NSWindowCollectionBehaviorFullScreenPrimary];
	[window toggleFullScreen:nil];
	return 1;
}
```

```cpp
// gs_frame.h, private:
#ifdef __APPLE__
	std::optional<bool> m_native_fullscreen_target;
#endif

// gs_frame.cpp
void gs_frame::set_fullscreen(bool fullscreen)
{
#ifdef __APPLE__
	if (m_native_fullscreen_target)
	{
		// A transition is running; apply the latest request when it ends.
		m_native_fullscreen_target = fullscreen;
		return;
	}

	switch (rpcs3_gs_frame_set_fullscreen(reinterpret_cast<void*>(winId()), fullscreen))
	{
	case 1: m_native_fullscreen_target = fullscreen; return;
	case 0: return;
	default: break; // not visible yet: fall through to Qt
	}
#endif
	// existing Qt path
}

bool gs_frame::is_fullscreen_window() const
{
#ifdef __APPLE__
	if (m_native_fullscreen_target)
	{
		return *m_native_fullscreen_target;
	}
#endif
	// existing body
}

// in gs_frame::event() or a changeEvent override, on QEvent::WindowStateChange:
#ifdef __APPLE__
	if (m_native_fullscreen_target)
	{
		const bool target = *m_native_fullscreen_target;
		m_native_fullscreen_target.reset();

		if (((windowState() & Qt::WindowFullScreen) != 0) != target)
		{
			set_fullscreen(target); // a request arrived mid-transition
		}
	}
#endif
```

For start-fullscreen, `show()` calls `QWindow::show()` and then immediately `set_fullscreen(true)`. AppKit may not have ordered the window in yet. Defer by one event-loop turn, so that the native path (and Game Mode) is used rather than the Qt fallback:

```cpp
// replace the direct set_fullscreen(true) in show() at :765
	QTimer::singleShot(0, this, [this]() { set_fullscreen(true); });
```

Remove the old `rpcs3_gs_frame_toggle_fullscreen` once nothing calls it.

**How to check.** Manual test: start fullscreen, press the fullscreen hotkey twice quickly, then double-click. The window always ends in the last requested state, and `set_fullscreen(true)` while fullscreen is a no-op.

**Commit message.** `qt/macos: make native fullscreen idempotent and coalesce mid-transition requests`

---

### XI-7 — Feedback-ring overflow masks all but the worst fault, and can lose the success watermark — VERIFIED

**What is wrong.** In the overflow branch of `post_feedback` (:5536–5569):

1. Only the single most severe dropped fault is kept. Any other dropped fault in the same overflow is never sent to `note_dropped`. `drain_feedback` (:5666–5669) then calls `confirm_through(success_completion)`, which marks those faulted commits **confirmed**. A readback or ZCULL result on such a commit is then trusted even though the commit never ran.
2. When a more severe fault replaces the stored one, the struct is rebuilt with `success_completion = 0` (:5557). Every success already recorded loses its owed confirmation. `prune_records` only pops from the front, so the queue stops pruning, and `await_confirmation` on those commits times out at 2 s, until a later overflow happens to cover them.

**Why it matters.** Overflow is rare, because the ring must fill before the RSX thread drains it. When it does happen, the device is usually under stress, and both outcomes are bad: stale data treated as good, and 2 s stalls.

**Exact change.** Keep a small bounded list of dropped faults. Preserve the watermark across replacements. If the list overflows, force recovery, because the queue is clearly in trouble and the epoch bump makes every outstanding readback stale anyway.

```cpp
// MTLCommandRecorder.h, overflow_record
			static constexpr u32 max_faults = 16;
			std::array<u64, max_faults> faulted{}; // completions of non-worst dropped faults
			u32 faulted_count = 0;
			bool faulted_overflow = false;
```

```cpp
// post_feedback, fault branch (:5550–5559)
			if (fault != gpu_fault::none)
			{
				std::lock_guard lock(m_overflow_lock);

				const bool replace = !m_overflow.present ||
					gpu_fault_severity(fault) > gpu_fault_severity(static_cast<gpu_fault>(m_overflow.fault));

				// The fault that is not kept as the worst still lost its commit.
				const u64 demoted = replace ? (m_overflow.present ? m_overflow.completion : 0) : completion;

				if (demoted)
				{
					if (m_overflow.faulted_count < overflow_record::max_faults)
						m_overflow.faulted[m_overflow.faulted_count++] = demoted;
					else
						m_overflow.faulted_overflow = true;
				}

				if (replace)
				{
					m_overflow.present = true;
					m_overflow.fault = static_cast<u32>(fault);
					m_overflow.index = index;
					m_overflow.epoch = epoch;
					m_overflow.completion = completion;
					m_overflow.code = error->code();
					// success_completion and the faulted list are kept
				}
			}
```

All dropped faults in one overflow share the epoch, because the overflow is cleared on each drain and `adopt_queue` drains first. If you can't guarantee that, store `{completion, epoch}` pairs and skip stale ones.

```cpp
// drain_feedback, after classifying the worst (:5660) and before confirm_through
		for (u32 i = 0; i < dropped_src.faulted_count; i++)
		{
			const u64 lost = dropped_src.faulted[i];
			note_dropped(lost);
			advance_completion(lost);
		}

		if (dropped_src.faulted_overflow)
		{
			rsx_log.error("Metal 4: %s recorder dropped more than %u fault records in one overflow; forcing recovery",
				m_debug_name, overflow_record::max_faults);
			m_queue_fault.store(queue_fault::ignored); // use the latch the fault switch uses for "recover"
		}
```

`confirm_through` then still runs. The lost commits are now in `m_drop_history`, so `confirmation_reached` / `any_dropped_in` report them as dropped rather than good. Check that the confirmation check consults the drop history before the `confirmed` flag. If it doesn't, skip the dropped completions in `confirm_through`.

**How to check.** Unit test T-3 (§7): fill the ring, then post fault A (minor), success S, and fault B (worse). After the drain:
- A and B are both in the drop history;
- S is confirmed;
- the record queue prunes.

**Commit message.** `rsx/metal4: keep every fault and the success watermark across a feedback overflow`

---

### XI-8 — ZCULL `query_ready` reports ready before confirmation; the result path then blocks — VERIFIED

**What is wrong.**
- `zcull_ctrl::query_ready` (`MTLZCULL.cpp` :330) returns true once the completion value has signalled. The comment at :336–339 still describes the pre-`5e15495ae` model, where signalled meant good.
- `get_occlusion_query_result` (:355) then calls `await_confirmation` (:405), which can spin for up to 2 s if feedback lags.
- The RSX common ZCULL code polls `query_ready` precisely so that it never blocks. This turns a poll into a hidden synchronous wait, in a game (DeS) that issues many occlusion queries.

**Exact change.** Add a non-blocking confirmation poll, and use it in `query_ready`:

```cpp
// MTLCommandRecorder.h, public:
		// True once value's commit is signalled and its feedback processed.
		// Drains pending feedback once; never waits.
		bool poll_confirmation(u64 value);

// MTLCommandRecorder.cpp
	bool command_recorder::poll_confirmation(u64 value)
	{
		if (confirmation_reached(value))
		{
			return true;
		}

		drain_feedback();
		return confirmation_reached(value);
	}
```

```cpp
// MTLZCULL.cpp, query_ready: replace the signalled check and the stale comment
	// Ready means the commit ran and its feedback was processed: a signalled
	// value alone can belong to a commit that faulted.
	return m_recorder->poll_confirmation(query->completion);
```

ZCULL runs on the RSX thread, which is the feedback owner, so the drain is legal there. `get_occlusion_query_result` keeps `await_confirmation` as the backstop for callers that skip the poll.

**How to check.** Instruments: no `await_confirmation` time under `get_occlusion_query_result` during DeS gameplay. Unit test: a query on a signalled but unconfirmed commit reports not ready.

**Commit message.** `rsx/metal4: ZCULL readiness waits for commit confirmation, without blocking`

---

## 4. Low

### XI-9 — Ledger "refuse" band is above where allocation is actually refused — VERIFIED

**What is wrong.**
- `memory_ledger::budget()` (`MTLMemoryLedger.h` :123) is 95% of the recommended working set.
- `level_for` (:137) places the 70/85/95 bands as percentages of the **budget**, so "refuse" starts at about 90% of recommended.
- `device::can_allocate` (`MTLDevice.cpp` :1209) refuses at 100% of the budget.
- The commit message and the comments describe 70/85/95 of the working set. The trim and reclaim bands therefore kick in earlier than documented, and "refuse" starts before allocations are actually refused.

**Exact change.** Define the bands against the recommended working set, so that the refuse band begins exactly where `can_allocate` refuses:

```cpp
		static pressure_level level_for(u64 bytes)
		{
			const u64 recommended = get().recommended();

			if (!recommended)
			{
				return pressure_level::normal;
			}

			const u64 scaled = bytes * 100;

			if (scaled < recommended * 70) return pressure_level::normal;
			if (scaled < recommended * 85) return pressure_level::trim;
			if (scaled <= recommended * 95) return pressure_level::reclaim; // == budget()
			return pressure_level::refuse;
		}
```

Add a `recommended()` accessor if one doesn't exist, and update the band tests. If the earlier bands were intended, keep the code and fix the comments and commit wording instead.

**Commit message.** `rsx/metal4: align ledger pressure bands with the allocation budget`

---

### XI-10 — Upload-ring shrink allocates the new buffer before releasing the old one — VERIFIED

**What is wrong.** At ~3970–3985, under `pressure_level::reclaim`, the recycle path calls `new_buffer(target)` first and then `defer_release(old)`. `defer_release` waits for the next commit, so for a while both rings are live. At the moment memory is scarcest, the shrink temporarily raises the total, and the new allocation can fail and leave the oversized ring in place.

**Exact change.** The slot is idle at recycle, so nothing in flight references its ring. Under reclaim, free first and let `alloc_upload` (:4816, which already handles a null ring) regrow on demand:

```cpp
			if (slot.upload_capacity > shrink_above)
			{
				if (reclaiming)
				{
					// The slot is idle, so no command buffer reads the ring:
					// release it before anything new is made.
					m_resources->release_idle(slot.upload_buffer);
					slot.upload_buffer = nullptr;
					slot.upload_capacity = 0;
					slot.upload_offset = 0;
				}
				else if (MTL::Buffer* shrunk = m_resources->new_buffer(target, MTL::StorageModeShared, mem_class::upload_ring))
				{
					m_resources->defer_release(slot.upload_buffer);
					slot.upload_buffer = shrunk;
					slot.upload_capacity = target;
				}
			}
```

`release_idle` is a new public `resource_manager` wrapper around the private `retire` (`MTLResourceManager.h` :424). Its precondition is that no in-flight command references the allocation. Add an `ensure` that the slot's completion value is at or below `signaled_value()`.

**Commit message.** `rsx/metal4: free an idle upload ring before shrinking under memory pressure`

---

### XI-11 — Clip-distance emulation: stale comment, no cost warning — VERIFIED

**What is wrong.**
- The `system_config.h` comment at :192 says "Metal has no clip distances". Metal has `[[clip_distance]]`, so the real reason is that SPIRV-Cross MSL 2.3 (`MTLShader.cpp` :123) and this pipeline don't route it.
- The emulation uses `discard` in the fragment stage (`MTLFragmentProgram.cpp` :644). On Apple TBDR that disables early-Z/HSR for every pipeline built with it, which is a measurable fill-rate cost.
- The UI tooltip doesn't mention any of this.

**Exact change.** Fix the comment. Add to the tooltip: "Costs fill rate on Apple GPUs; enable only for titles that need user clip planes." For the long term, see P-5 below.

**Commit message.** `rsx/metal4: correct the clip-distance comment and document its cost`

---

### XI-12 — `valid_plane` compares a width in texels with a stride in bytes — VERIFIED

**What is wrong.** `valid_plane(width, height, stride)` (`MTLComputeBounds.h` :34) checks `stride >= width`. For formats wider than 1 byte per texel this is too loose: a 4-byte format with `stride == width` passes, and the compute pass reads past each row.

**Exact change.**

```cpp
	constexpr bool valid_plane(u32 width, u32 height, u32 stride_bytes, u32 bytes_per_texel) noexcept
	{
		const u64 row = u64{ width } * bytes_per_texel;
		return width && height && bytes_per_texel && stride_bytes >= row &&
			u64{ stride_bytes } * (height - 1) + row <= 0xFFFFFFFFull;
	}
```

Update the callers to pass the format's texel size, and add the matching test.

**Commit message.** `rsx/metal4: validate compute planes in bytes, not texels`

---

### XI-13 — `f7765a374` fault-frame symbolisation is dev-only and over-described — VERIFIED

The `dladdr` frame capture (`MTLSync.cpp` ~575) is inside an EXCISE block, so release builds don't have it, yet the commit message reads as a release diagnostic. It also calls `dladdr` on the fault path, which is fine for a one-shot report. Either reword the commit note in the changelog, or keep the frame capture in release behind the existing fault log, since it is cheap and runs only once per fault. No code fix is required.

---

## 5. Performance

Nothing here was measured in this round. Each item names the cost, the fix, and how to measure it. First re-establish a baseline: the 212 s DeS route on the A18 Pro, compared against 2026-12-06. Then land XI-1 and XI-3, then measure again.

**P-1. Confirmation latency on readbacks and labels.**
- *Cost.* After 64 `switch_thread` spins, `await_confirmation` (:2894) and `await_value` (:3053) sleep in 1 ms steps. Each readback whose feedback is a little late costs a whole millisecond, which is 6% of a 60 Hz frame.
- *Fix.* Drop the sleep step to about 50 µs. macOS honours that resolution, and the waits are bounded by the 2 s deadline anyway:

  ```cpp
  std::this_thread::sleep_for(std::chrono::microseconds(50));
  ```

  Together with XI-8, this removes most confirmation stalls from the ZCULL path.
- *Measure.* Instruments time profile: total time in `await_confirmation`.

**P-2. FPCR writes for the default-NaN scope.**
- *Cost.* `InsertDefaultNanScope` writes FPCR (an `MSR`) at block entry and exit, and around calls. On Apple cores `MSR FPCR` is serialising, at tens of cycles. Short vector blocks may pay more in MSR than they save in NaN fixups.
- *Fix.* Apply the scope only when a block has at least N vector FP results (start with 4) and no calls, and fall back to the per-result fixup otherwise. Keep the configuration toggle.
- *Measure.* PPU-bound scene fps with `ppu_fix_vnan` on, scope on vs off.

**P-3. Present snapshot copy per flip, behind a queue-wide barrier.**
- *Cost.* `MTLPresentFrame.cpp` ~735–865 copies the full frame into the snapshot ring on every flip. The barrier at ~851 waits on all write stages of the queue. On TBDR that is a full-frame blit plus a pipeline drain every frame.
- *Fix, in order.*
  1. Narrow the barrier to the stages that actually write the source: fragment for render targets, blit/compute only when they are the producer.
  2. Skip the copy when the compositor can sample the surface directly under the present ticket, as long as the surface can't be reused before the ticket retires.
- *Measure.* GPU frame time in the Metal System Trace before and after the change.

**P-4. LLVM compile threads limited to E-cores.**
- *Cost.* `system_utils.cpp` :26 sets the LLVM thread count to the E-core count, and the SPU workers to E/2 (`SPUCommonRecompiler.cpp` :9228). That is right during gameplay. During the boot-time PPU/SPU cache build, nothing else is running, and on the A18 Pro this leaves both P-cores idle and makes first boot about 1.5–2 times slower.
- *Fix.* Use all cores while the boot-time cache build runs, and E-cores only for background compilation once the game is running.

**P-5. Clip emulation `discard`.**
- *Cost.* See XI-11. Every pipeline compiled with the option loses early-Z/HSR.
- *Fix.* Route native `[[clip_distance]]` through SPIRV-Cross. It is supported for MSL, and needs the vertex output decorated and `msl_options` set at MSL 2.3 or later. That removes the discard entirely.
- *Interim.* Emit the discard only in pipelines whose vertex program writes clip distances. The key already knows this through `c%u`. Today it is emitted for every pipeline when the option is on.

**P-6. Commit storm from hint and label deadlines.**
- *Cost.* Hint commits fire after 1 ms (`MTLSync.cpp` :136) and label commits after 150 µs (:195). A title that polls semaphores tightly can force several extra commits per frame, each with a feedback record and a ledger record.
- *Fix.* Count commits per frame by reason (the probe counters already exist on dev). If label-forced commits are more than 3 per frame, coalesce: one label commit per frame unless a CPU waiter is actually blocked on it.

**P-7. Earlier open performance items.** Review IX's PF-1 to PF-12 that are not marked done remain open. Re-rank them after the re-measure rather than carrying over the old order.

---

## 6. Hacks and workarounds inventory

**`release/metal4` (`a8d482a98`).** The scrub is clean: no EXCISE blocks, no `TODO(excise)`, no probe `getenv`. However, it was cut at `6af280ade`, so it is missing every commit after that (memory ledger, clip emulation, compute bounds, topology, default-NaN, fullscreen, fault frames). XI-2, XI-4, XI-7 and XI-8 affect code that is already on release.

**`metal4-dev` at `f854273ab`.**
- 152 EXCISE blocks and about 600 `TODO(excise)` markers.
- 20 `getenv` switches, all reported by `active_switches`, which is good.
- About 23% of the Metal source lines are diagnostic-only.

The risk is not the diagnostics themselves but testing a different binary from the one that ships. Recommendation: build and unit-test the scrubbed tree in CI on every push to `metal4-dev`, not just at release cuts, so that a fix that depends on diagnostic-only state is caught early.

**Real workarounds in the shipping path, which should be documented as such.**

| Workaround | Where | Why it exists | Exit |
|---|---|---|---|
| Clip-distance emulation via `discard` | XI-11 | SPIRV-Cross route not wired | P-5 native clip distances |
| Default-NaN FPCR scope | `be8a24a0e` | speed over per-result fixups | keep, with XI-5 and P-2 |
| SPU concurrency auto-limit on Apple | `dfaa8bfe0` | unmeasured guess | XI-3, then measure |
| Confirmation waits on readback | `5e15495ae` | completion event can race the fault record | P-1 latency, keep design |
| Snapshot copy per flip | PF-8 | present must not read a surface the guest reuses | P-3 |
| `MTL_FORCE_DEPTH_MIRROR` and other probe switches | dev only | investigation | excised in release (fine) |

`DS-STROBE-INVESTIGATION.md` was not touched.

---

## 7. Tests to add

| ID | Test | Guards |
|---|---|---|
| T-1 | `auto_spu_concurrency_limit` table (0, 2, 3, 4, 6, 7, 10, 12) | XI-3 |
| T-2 | Recorder: a drop without writes does not pin; a drop with writes pins until consumed; a drop below the horizon owes a full invalidation; 1,000 commits after a present drop keep the record count bounded | XI-2 |
| T-3 | Overflow: fault A, success S, worse fault B all dropped → A and B dropped, S confirmed, queue prunes; more than 16 faults forces recovery | XI-7 |
| T-4 | ZCULL: signalled but unconfirmed query → not ready; confirmed → ready; no wait | XI-8 |
| T-5 | `tests/test_ppu_default_nan.cpp`: `VNMSUBFP` with `inf*0` → `0x7FC00000` | XI-5 |
| T-6 | `level_for` boundaries at 70/85/95% of recommended, and refuse == `!can_allocate` | XI-9 |
| T-7 | `valid_plane` with 4-byte texels and stride == width → false | XI-12 |
| T-8 | Topology cache: two calls → one sysctl (inject a counter in debug builds) | XI-1 |

---

## 8. Workflow map at `f854273ab`

- **Frame.** RSX `begin` → `command_recorder::open` (slot) → draws → `commit_slot` (:5335). At commit: `drain_feedback`, `open_record` with the writes and labels, then `commitWithFeedback` with the completion value and epoch.
- **Feedback.**
  - Producer: the dispatch thread runs `post_feedback`, which writes to the lock-free ring, or to the overflow record when the ring is full (XI-7).
  - Consumer: the RSX thread runs `drain_feedback`, then `process_feedback` (:5679), which applies the stale-epoch guard (:5747).
  - The fault switch (:5957) either confirms the commit, or calls `note_dropped` and sets the queue latch.
- **Sync.**
  - `write_label` (:4880) / `resolve_label_target` (:4866) queue label writes.
  - `sync_label` confirms (:5012/:5028).
  - CPU waiters use `await_value` (:3053), and hint/label deadline commits run from `MTLSync.cpp`.
- **Readback.** The texture cache flush encodes a copy, then calls `await_confirmation` (:2894). If the commit was dropped, the surface is invalidated instead of trusted.
- **ZCULL.** `query_ready` (:330) is the XI-8 change; then `get_occlusion_query_result` (:355) → `await_confirmation` → `any_dropped_in` (:417).
- **Present.** The flip goes to the present recorder, then a snapshot copy (P-3), then a present ticket, then the worker settles (~1970). A present fault only logs, which is why XI-2 matters.
- **Memory.**
  - `new_buffer`/`new_texture` charge the ledger.
  - `level()` drives the trim/reclaim behaviour (ring shrink, XI-10).
  - `can_allocate` gates large allocations.
  - `retire` releases.
- **Recovery.** A queue fault latch leads to hang handling (`MTLGSRender.cpp` ~1087–1117), then `invalidate_dropped_commit_writes` (:104), then `adopt_queue` (:3626), which bumps the epoch and clears the records and drops.

---

## 9. Source ledger (`f854273ab`)

| File | Lines | Topic |
|---|---|---|
| `Emu/Cell/SPUThread.cpp` | 623–640, 4562 | watchdog ctor, per-MFC construction (XI-1, XI-3) |
| `util/sysinfo.cpp` | 1178, 1205 | uncached sysctl (XI-1) |
| `Emu/Cell/PPUTranslator.cpp` | 70, 245, 282, 383, 642, 1856–1881 | stop check, DN list, VNMSUBFP (XI-4, XI-5) |
| `Emu/RSX/MTL/MTLCommandRecorder.cpp` | 2788–2894, 2975–3003, 3053, 3626–3669, 3955–3990, 4816, 5335–5345, 5525–5670, 5679–6047 | ledger, drops, waits, ring shrink, feedback (XI-2, XI-7, XI-10, P-1) |
| `Emu/RSX/MTL/MTLCommandRecorder.h` | 1264–1278 | `overflow_record` (XI-7) |
| `Emu/RSX/MTL/MTLGSRender.cpp` | 104, ~1087–1150 | recovery, present fault (XI-2) |
| `Emu/RSX/MTL/MTLZCULL.cpp` | 330–341, 355, 405, 417 | ZCULL readiness (XI-8) |
| `Emu/RSX/MTL/MTLMemoryLedger.h` | 123, 137 | bands (XI-9) |
| `Emu/RSX/MTL/MTLDevice.cpp` | 465, 1209 | ledger reset, `can_allocate` |
| `Emu/RSX/MTL/MTLResourceManager.h` | 343, 424 | `defer_release`, private `retire` (XI-10) |
| `Emu/RSX/MTL/MTLComputeBounds.h` | 34 | `valid_plane` (XI-12) |
| `Emu/RSX/MTL/MTLFragmentProgram.cpp` | 644 | clip discard (XI-11, P-5) |
| `Emu/RSX/MTL/MTLPresentFrame.cpp` | ~735–865, ~1970 | snapshot copy (P-3) |
| `Emu/RSX/MTL/MTLSync.cpp` | 136, 195, ~575 | commit deadlines, fault frames (P-6, XI-13) |
| `Emu/system_config.h` | 192–195 | clip option comment (XI-11) |
| `Emu/system_utils.cpp` | 26 | LLVM threads (P-4) |
| `Emu/Cell/SPUCommonRecompiler.cpp` | 9228 | SPU workers (P-4) |
| `rpcs3qt/gs_frame.cpp` | 449, 461, 498, 765 | fullscreen (XI-6) |
| `rpcs3qt/gs_frame_mac.mm` | 13 | native toggle (XI-6) |

---

## 10. Patch plan, in order

Each step is a separate commit. Steps 2, 4, 7 and 8 also need to reach `release/metal4`, through the normal fast-forward squash (never force-push).

1. **XI-1** `util: cache Apple core topology instead of querying sysctl on every call` + T-8.
2. **XI-2** `rsx/metal4: pin the commit ledger only for drops that lost surface writes` + T-2.
3. **XI-3** `spu: fix Apple concurrency default underflow and compute it once` + T-1.
4. **XI-4** `ppu: use IsStopped(true) in the translator constructor too`.
5. **XI-5** `ppu: keep VNMSUBFP out of the default-NaN scope` + T-5.
6. **XI-6** `qt/macos: make native fullscreen idempotent and coalesce mid-transition requests`.
7. **XI-7** `rsx/metal4: keep every fault and the success watermark across a feedback overflow` + T-3.
8. **XI-8** `rsx/metal4: ZCULL readiness waits for commit confirmation, without blocking` + T-4.
9. **P-1** `rsx/metal4: wait for confirmation in 50 µs steps instead of 1 ms`.
10. **XI-9 to XI-12** Low fixes, with T-6 and T-7.
11. Re-measure the 212 s DeS route on the A18 Pro, then re-rank P-2 to P-7.

**Exit criteria for "production-ready":**
- steps 1–8 are merged and on release;
- all unit tests pass on the scrubbed tree;
- a 30-minute DeS soak on the A18 Pro shows no record-queue growth (the dev probe `recorder/records` stays flat), no `await_confirmation` timeouts, and the frame rate is at least the 2026-12-06 baseline.

---

## 11. Upstream PR candidates

**Scope.**
- Every non-Metal commit on `metal4-dev` from our first commit (`7ea48af32`) to `f854273ab`.
- The fork's real upstream base is `47f8b6274`, our merged [#20125](https://github.com/RPCS3/rpcs3/pull/20125). The local `upstream/master` ref is stale (2026-11-25), and the `upstream` remote no longer exists.
- Each candidate was checked against current upstream `master` (`5a5610783`, 2026-12-16) through `gh api`. Every §11.1 fix still targets unchanged upstream code.
- Earlier merged PRs from this account: [#20125](https://github.com/RPCS3/rpcs3/pull/20125), [#19847](https://github.com/RPCS3/rpcs3/pull/19847), [#19838](https://github.com/RPCS3/rpcs3/pull/19838).
- Nothing was built.

### 11.1 Ready now: small, self-contained fixes to upstream code

| # | PR topic | Our commits | Upstream evidence (`master` @ `5a5610783`) | Notes |
|---|---|---|---|---|
| U-1 | `cellDmuxPamf`: search the whole section for the pack start / program end code, like LLE | `d86ed7fee` | Old comment "doesn't set its current reading position" still present | Includes the `test_dmux_pamf.cpp` change. Cleanest candidate. |
| U-2 | RSX FIFO: bound the cache span when `put` is behind the cache base after a ring wrap | `e498df46a` + `9b70fad9f` (squash) | `RSXFIFO.cpp:151` still `std::min<u32>((put \| 0x7f) - m_cache_addr, …)` | The subtraction wraps around to about 4 GiB. Explain the wrap sequence, or attach a trace; FIFO maintainers are careful here. |
| U-3 | PPU patch helpers: the boot cache build must not stop while the emulator reports "loading"; the translator must not create the registry | `806cee4d4` + `211d936e3` + the XI-4 fix | `ppu_initialize_patch_helpers` still has `if (Emu.IsStopped())`; the translator constructor still calls `g_fxo->need<ppu_patch_block_registry_t>()` | XI-4 (`PPUTranslator.cpp:70` → `IsStopped(true)`) is our own regression from `211d936e3`, so it has to land in the same PR. |
| U-4 | GLSL interpreters: zero the register files in full and initialise the vertex call stack | `9f4b2888d` without `MTLDevice.h` | `VertexInterpreter.glsl` `vec4 temp[32];` and `callstack[]` uninitialised | Affects GL and Vulkan. Bump their interpreter or shader cache version instead of ours. |
| U-5 | Fragment decompiler: exact NaN/infinity in the f16 clamp helpers under relaxed math | `b8f508de3` | `val * 1e35` still used twice | Relevant upstream through MoltenVK's fast-math MSL. |
| U-6 | `thread_ctrl::scoped_priority` restores the saved class/priority instead of 0 | `919d1d2be` | Destructor still `set_native_priority(0);` | Check upstream's Apple QoS mapping in the PR text. |
| U-7 | macOS: drop the `THREAD_AFFINITY_POLICY` call | `fcb9d3213` | Still present in `Thread.cpp` | XNU on arm64 can't honour it, so it is one Mach trap per thread start for nothing. |
| U-8 | Texture cache: skip the flush copy when the readback produced no source, instead of `ensure` | `f18780b1f` | `ensure(src != nullptr)` still present | Weakest of this group. It is only a real bug if an upstream backend's `map_synchronized` can return null, so show that path or drop the PR. |

### 11.2 Possible later: needs a Review XI fix or measurements first

**Needs the Review XI fix first.**

| # | Topic | Our commits | Blocker |
|---|---|---|---|
| U-9 | Apple compile/SPU worker defaults from the P/E-core topology, plus the `sysinfo` helpers | `dfaa8bfe0` | XI-1 (cache the sysctl), XI-3 (underflow and policy), then data for 4P and 2P machines |
| U-10 | AArch64 PPU default-NaN scope for blocks with only vector results | `be8a24a0e` | XI-5 (`VNMSUBFP`), then numbers for the FPCR write cost vs NaN fixups (P-2) |
| U-11 | Native macOS fullscreen for the game window | `06fb4f5e8` | XI-6 (idempotent toggle, requests during the animation). Maintainers may want it behind a setting. |

**Needs numbers in the PR description.**

| # | Topic | Our commits | What to measure |
|---|---|---|---|
| U-12 | `busy_wait` uses `WFE` on macOS instead of an `ISB` spin | `2b78a0d11` + `668da59fb` (squash) | Wake-up latency and package power; cite the XNU WFE event-stream period |
| U-13 | SPU LLVM compile workers at a lower priority | `799061e73` | Shader/SPU compile stutter. It also changes Windows/Linux behaviour, so measure one of those too. |
| U-14 | XNU: Mach thread switch instead of `sched_yield` in SPU and RSX waits | part of `136791ff6` + `4acbe1bb4` without the `MTL/` files | SPU-heavy title fps and frame-time variance |
| U-15 | 128-byte reservation stride on Apple silicon | `c924b81dc` | Bumps the SPU cache version. Reservation-heavy titles, before and after. |
| U-16 | `STVLX`/`STVRX` lowered as merge stores | `4aa85b8e1` + `b3e56b281` (squash) | PPU-bound benchmark, plus a test that the neighbouring bytes are untouched (`b3e56b281` fixed exactly that) |
| U-17 | Faster range hashing (whole-range vertex hash, four FNV lanes, word-at-a-time program fingerprints, backend capability) | `a9658ee86`, `6f9f5d373`, `70f30511f`, `d6e3adb25`, `3b391aa5a`, `010af6460` | Currently enabled only for Metal, so it needs Vulkan/GL hit-rate and CPU-time data before turning it on there |

**Needs a repro or a discussion first.**

| # | Topic | Our commits | Why |
|---|---|---|---|
| U-18 | JIT: W^X window with one owner, plus instruction-cache publishing on every path | `7345dced1` + `3a312abb3` + `572a55422` + `da65c4c35` (squash) | Possibly a real upstream bug: upstream `JITLLVM.cpp` has no instruction-cache flush on the `addObjectFile` (object cache) path. It changes core JIT code, so open an issue with a repro first. `572a55422` and `da65c4c35` only fix bugs in `7345dced1` and must not be sent separately. |
| U-19 | Fragment/vertex interpreter instruction-fetch bound and step-cap gating | `18157d3f4`, `a93e725c1` | Compare against kd-11's interpreter flow-control fixes first (`ecb1f704c`, `bd4c1dbaa`). The step cap may be ours only. |
| U-20 | Two-stage PGO build flow | `1b548c944` | Optional. Ask whether the maintainers want it in CMake. |

### 11.3 Not for upstream as PRs

| Area | Commits | Reason |
|---|---|---|
| Metal 4 backend | everything under `rpcs3/Emu/RSX/MTL/`, the `test_rsx_metal4_*` tests | About 130K lines plus our scrubber and diagnostics. Needs maintainer agreement in a discussion or issue before any code. |
| KosmicKrisp driver selection | `7ea48af32` | 3.7K lines, and it builds Mesa in CI. At most a much smaller "choose the Vulkan driver on macOS" change, after discussing it. |
| Native CPU tier | sub-page guard, IBTC, region formation, page index, code-chunk reuse, fault decode and stubs (`096df8e62`, `9165c2857`, `80910229a`, `1b90024d1`, `e9a0d109f`, `9f59858e9`, …) | Experimental, and only built behind the native tier |
| Fixes to our own regressions | `b5be7a207` (our `b94969fed`), `da65c4c35` (our `7345dced1`), the XI-4 site | Upstream never had the bug. These fold into the matching upstream PR (U-3, U-18) where needed. |
| Cache identity from source hashes | `3f836d985`, `a7bd1cf47` | Fork build tooling |
| Demon's Souls strobe investigation | `RSXProgramWriteWatch.h`, `rsx_surface_diag.h` (`3afae2f0a`), watch commits | Diagnostics only |
| FIFO parser rewrite | `049e23b71`, `2abe58e61` | Reverted by `a414b518c` |
| Fork infrastructure | CI, release scrubber, docs, issue templates, CRLF commits, `ee211098b` tooltip | Fork-specific |

### 11.4 How to prepare them

1. Run `git remote add upstream https://github.com/RPCS3/rpcs3.git && git fetch upstream`.
2. For each topic, create a branch from `upstream/master` in this checkout (no new worktree) and cherry-pick or squash the listed commits. One topic per PR.
3. Remove our internal IDs (C-25, C-35, CPU-1, CPU-7, PF-4, PF-10, …) and all references to review docs from comments and commit messages. Keep the comments that explain a constraint.
4. Drop every hunk under `rpcs3/Emu/RSX/MTL/` and the Metal tests. Retarget cache-version bumps at the GL and Vulkan generators.
5. Upstream CI builds every PR. The §11.2 PRs need numbers you measured yourself in the description.
6. Push to `hsakaminusone/rpcs3` as hsaka, then open the PRs against `RPCS3/rpcs3:master`.

**Suggested order:** U-1, U-2, U-3, U-4, U-5, U-6, U-7, then U-8 if the null path is real. After the Review XI fixes: U-9 to U-11. Then the measured ones, U-12 to U-17.

---

## 12. Major pending work

**Sources.**
- This review.
- REVIEW IX §1.2, §6 and §7 (S-1 to S-8).
- `docs/research/metal4/design/METAL4-TODO.md` and `DS-STROBE-INVESTIGATION.md`, both last updated 2026-12-09.
- `DESIGN-REMAINING.md`.
- Greps of `rpcs3/Emu/RSX/MTL/` at `f854273ab`.

Static only: an item listed as open was checked in the code where possible. Items 1–3 decide everything after them.

### 12.1 Release blockers

- XI-1 to XI-8 (§2–§3).
- `release/metal4` (`a8d482a98`) is missing the 11 commits after `6af280ade`. XI-2 and XI-4 are already on release, so the fixes have to be fast-forwarded there too.

### 12.2 Demon's Souls rendering defects: root cause unknown

`DS-STROBE-INVESTIGATION.md` §0.1 still answers "Not yet" for three symptoms:

1. the floor and water flash white;
2. whole frames go black/grey (85–99% black) or 92–94% white;
3. the sharpness split: only the right half is sharp, with a seam at x = 640.

The next experiment (§0.3) is already implemented but has never been run:
- `MTL_PROBE_VARIANT=serialise` (one command per encoder, wait-idle per draw) separates a missing GPU ordering dependency from a content bug;
- `sentinel` and `poison` then name the surface that was never painted.

For the target title this is the largest functional gap. It must be run on a dev build, because the probes are excised from release.

### 12.3 Performance: unmeasured since 2026-12-06

- There has been no A18 Pro run since the stall fixes (REVIEW VIII §7.3 Neo run, X-9/X-10 experiments). The 30 fps target through the exposure scene is unconfirmed.
- Known hotspots already measured on dev builds:
  - **L30:** the semaphore wait is a spin taking 1,259 ms over 10 s, which is 12.6% of wall time, at about 190 k entries a frame;
  - **L31:** 10.1% of flips have the compositor refuse the frame and present a clear.
- **`MTLSync.cpp:418` TODO:** the RSX thread faults on a protected page it owns, every frame, and the access that causes it hasn't been found. The flush runs in place as a workaround.
- After the re-measure, rank P-1 to P-7 (§5) and REVIEW IX's open PF items (PF-1, PF-2, PF-3, PF-6, PF-7, PF-8, PF-12).

### 12.4 Parity rows still open

`METAL4-TODO.md` has 16 `open` rows, but it is stale. FSR (F3), RCAS (F2), draw batching (DR10) and high-precision Z (F9) all have code at `f854273ab`. **Refresh the TODO first.** Rows that still look open:

| Row | Gap | Where |
|---|---|---|
| PF8 | A nil drawable, or one without a texture, drops the frame | `MTLPresenter.cpp` |
| SY6 | Dedicated placement heaps are never destroyed; the pool keeps its high-water mark | `MTLResourceManager.cpp` |
| SY10 | An MSAA colour clause resolves, then the on-demand resolve can run again | `MTLFramebuffer.cpp` |
| TX5 | Custom border colour lost (re-check: border-colour code exists) | `MTLSamplerState.cpp` |
| TX10 | A scaled texture copy is skipped | `MTLTextureCache.cpp` |
| TX11 | Surface compatibility requires the exact host pixel format | `MTLTextureCache.h` |
| L128 | `sync_get()` can publish GET up to 1 KB ahead when `addr > put` | `RSXFIFO.cpp` (see U-2) |
| L111 | The colour probe can't tell "wrote zero" from "no fragment ran" | probe facility (dev only) |

Also open: REVIEW IX's G-5 (shutdown on device loss; the drain path is mostly dead code), ST-5/ST-8 (finish and test), ST-6 (16K-page ZCULL, [#19610](https://github.com/RPCS3/rpcs3/issues/19610), tracing only), and C-8, C-9, C-12, C-17, C-18, C-36.

### 12.5 Memory pressure on the 8 GB device

The ledger and bands landed (`f9d87fe27`), but most of the response is missing:

- no purgeable idle heaps (no `setPurgeableState` anywhere in `MTL/`);
- caches and pools don't shrink (SY6; REVIEW VII M-4, M-6);
- no global budget across caches (M-7), and the budget reporting and pressure response from M-2 and M-5 are only partly done;
- XI-9 and XI-10 should be fixed first, so that the bands mean what they say.

### 12.6 Metal 4 features not started (REVIEW IX §7)

| ID | Feature | State at `f854273ab` |
|---|---|---|
| S-1 | Flexible (unspecialized) pipelines, the fix for first-sight compile stutter | none |
| S-2 | Pass merging, tile shaders and imageblocks | none (only transients in tile memory, `270487506`) |
| S-3 | MetalFX upscaling | none (FSR1 port exists) |
| S-4 | Frame pacing on ProMotion / variable refresh | `CAMetalDisplayLink` exists, no pacing contract |
| S-5 | Replay-based regression testing | none |
| S-7 | A shader front-end that stutters less (interpreter that terminates by construction, then direct emission) | interpreter with step caps exists; direct emission not checked in this pass |
| S-8 | Indirect command buffers for repeated draw streams | none (optional) |

Pipeline archives, `MTL4ArgumentTable`, `MTL4::Compiler` and residency sets are already in place.

### 12.7 Code health and testing

- Very large files: `MTLCommandRecorder.cpp` (6,064 lines), `MTLDrawEmit.cpp` (3,642), `MTLDrawPrepare.cpp` (3,211), `MTLGSRender.cpp` (2,792). REVIEW IX P-6 (split `end_draw`, `emit_geometry`, `present_frame`) has not started.
- Dev diagnostics: 152 EXCISE blocks, about 600 `TODO(excise)` markers, and about 23% of lines diagnostic-only. Build and unit-test the scrubbed tree in CI on every push (§6).
- 16 host-side `test_rsx_metal4_*` files, but no end-to-end replay or on-device smoke test. The missing REVIEW IX tests are T-B2, T-1, T-B4 and T-B7, plus §7 of this review.
- REVIEW IX P-5: delete the stale `METAL4-REVIEW-IMPLEMENTATION.md`.

### 12.8 Release engineering

CI only ad-hoc signs the app (`codesign -s -` in `.ci/deploy-mac.sh`). Notarisation, crash reporting and symbol upload are missing. REVIEW IX lists them as required before a public default.

### 12.9 Outside the backend, but affecting its performance

- The native CPU tier is experimental, and the PPU region translator (CPU-12) is built but unused.
- The SPU topology defaults need the XI-3 rework and measurements.
- REVIEW IX CPU-3, CPU-5, CPU-8, CPU-14, CPU-16, CPU-17 and CPU-19 are open.

### 12.10 Suggested order

1. XI-1 to XI-8, then fast-forward `release/metal4` (12.1).
2. A18 Pro re-measure plus the strobe probe runs (12.2, 12.3).
3. Refresh `METAL4-TODO.md`, then close the real parity rows (12.4).
4. Memory-pressure response (12.5).
5. Semaphore spin (L30) and refused compose (L31).
6. Flexible pipelines (S-1), then frame pacing (S-4).
7. Signing, notarisation and crash reporting (12.8).
8. Function splits and the replay test harness (12.7, S-5), in parallel with 4–7.
