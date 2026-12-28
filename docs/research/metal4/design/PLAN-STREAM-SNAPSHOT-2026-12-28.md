# Plan — snapshot streams (Review XII §7.1, G3-2)

Status: **implemented behind the `stream-snapshot` probe; device validation
outstanding.** The policy, concrete cache, frame wiring, vertex staging and
invalidation hooks are in place; the static audit in section 10 is complete,
and default behaviour stays the ring path until a device run confirms it. This
document turns the snapshot-stream study into an ordered implementation
checklist and records where it has to be tightened to match
`review/METAL4-BACKEND-REVIEW-XII.md` §7.1–§7.2.

Prerequisite: Step 17 (one owner for page protection, §7.2) is the uncommitted
working-tree change on `metal4-dev`: `Utilities/page_protection_table.{h,cpp}`
now owns holds for texture sections, ZCULL pages, prelocked blit ranges and
(once added) snapshot streams through `rsx::host_page_protection()` in
`rpcs3/Emu/RSX/Host/MM.h`.

---

## 1. Review contract (§7.1 rules)

| # | Rule in REVIEW XII §7.1 | Implementation consequence |
|---|---|---|
| 1 | Every range starts in the ring | Default path stays the existing persistent-ring copy; snapshot lookup is additive |
| 2 | Promote after the same range and content is seen in 3 consecutive frames and is at least 16 KB | Per-frame observability, not per-draw; track content during probation; never promote below 16 KB |
| 3 | Protect pages read-only first, then copy, then set `valid` | Order is `acquire(ro)` → `mm_flush` → copy through `vm::_ptr` → `valid.store(true)`; any failure rolls back |
| 4 | On a write fault clear `valid`, release the pages, do not free the buffer | Fault invalidation releases only this cache's page holds; buffer stays allocated for reuse |
| 5 | Valid lookup binds the snapshot; invalid lookup uses the ring and restarts the counter | No hash, copy or ring allocation on a hit; miss resets `stable_frames` |
| 6 | Free through `defer_release` | Every Metal buffer retirement goes through `resource_manager::defer_release`, including LRU eviction, demotion and shutdown |
| 7 | Demote permanently after 3 invalidations within 60 frames | Windowed invalidation count per key; demoted entries never re-protect |
| 8 | Cap 64 MB on 8 GB devices, 256 MB elsewhere, LRU first, own ledger class | `memory_ledger::recommended()` selects the cap; `mem_class::stream_snapshot`; evict least-recently-used entries |
| 9 | Copy through `vm::_ptr` so an overlapping render target is flushed first | Promotion copy reads guest bytes through `vm::_ptr`, synchronously on the RSX thread; do not route promotion through the async DMA offloader |
| 10 | Confirm non-faulting writers reach invalidation | `write_barrier`, `on_invalidate_memory_range`, render-target/surface write setup and the access-fault path must all invalidate; keep the probe gate default-off until the audit is recorded |

The "free a snapshot" rule is about the buffer on demotion/eviction/shutdown;
invalidation (rule 4) clears `valid` and releases page holds without freeing.

---

## 2. Reconciliation with the snapshot study

The study's design is the base. These are the points checked against the review
and corrected or made explicit for implementation:

1. **One buffer per snapshot, not a shared slab, is the first implementation.**
   `resource_manager::new_buffer(length, StorageModeShared,
   mem_class::stream_snapshot)` satisfies the ledger-class requirement, keeps
   `offset = 0`, and releases through `defer_release`. A slab allocator is a
   later optimisation only if measurement needs it; the snapshot struct keeps
   `offset` so the layout does not have to change.
2. **Promotion copies guest bytes synchronously through `vm::_ptr`.** The
   existing `write_vertex_data_to_memory` uses `dma_manager::copy`, which for
   `> 3584` bytes enqueues an offloader copy and returns before the bytes are
   present. Promotion cannot publish `valid` before the bytes exist, and an
   offloader copy would fault on the snapshot's own read-only hold without the
   RSX-thread ordering. For the cacheable single-interleaved-block persistent
   path, the snapshot is the contiguous raw guest span for that block; copy it
   with `std::memcpy` from `vm::_ptr` on the RSX thread while promoting. The
   ring path keeps its existing behaviour.
3. **The snapshot guest span is the block's calculated span, not
   `cache_address` from `vertex_base`.** For modulo/frequency layouts
   `calculate_required_range` can start at a different vertex than
   `stage_window.base`. Use
   `draw::vertex_block_span(block.real_offset_address, block.attribute_stride,
   block.calculate_required_range(vertex_base, vertex_count))` (already pure and
   unit-tested) as the guest range and `required.first` as its length.
4. **The key still includes the conversion contract.** The persistent copy is
   raw bytes for one block, but the key must not alias a different layout that
   happens to produce the same address and length. Include the block's
   conversion-relevant layout signature (stride, base offset, attribute
   locations, type/size/offset, modifier/frequency bits that affect the copied
   bytes). The ring `weak_vertex_cache` stays keyed as today.
5. **One page hold per page in the cache, regardless of how many snapshots
   cover it.** Keep a per-page reference count in the cache. Acquire the table
   hold only on `0 -> 1`; release only on `1 -> 0`. This avoids `u16` counter
   churn and makes page-wide write invalidation release exactly the cache's
   hold.
6. **Write-fault invalidation clears every snapshot sharing the faulting host
   page.** A single page hold can be shared by several ranges. Invalidate all
   entries on the page, clear their `valid`, reset their probation counters,
   then release the page hold once. Do not free their buffers.
7. **Handled semantics on a shared page.** Snapshot invalidation alone reports
   the fault as handled only when the page's effective protection is `rw` after
   the release. If the table still reports another hold (`ro` or `no`), let the
   remaining owner's existing path handle the fault; do not return `true` for a
   page that remains protected. The texture-cache exemption remains as today.
8. **The DMA offloader path must also invalidate snapshots.** The early return
   in the offloader branch of `on_access_violation` services the RSX thread
   later; snapshot invalidation must run on the RSX thread when that deferred
   fault is drained (or directly under the cache lock before the early return,
   without encoding or freeing anything).
9. **Unmap uses `release_preserving`.** `on_invalidate_memory_range` with an
   unmap/removal cause must forget the cache's holds with
   `release_preserving(pages, ro, preserve)` so an uncommitted/faulting page is
   not handed to `mprotect`; still-committed pages release normally. Never
   call `page_protection_table::reset()` for this cache.
10. **Promotion failure is a ring fallback.** Allocation failure, a
    non-committed address, protection failure or a fault during the promotion
    copy leaves `valid == false`, releases any acquired page holds, and uses
    the ring for that draw.
11. **Default-off gate and counters.** Gate the snapshot lookup/promotion
    behind the existing internal dev probe `probe::variant("stream-snapshot")`
    (no new `cfg` setting). Default behaviour is bit-for-bit today's ring path.
    Add counters for hits/misses, promotions, copies, invalidations, evictions
    and permanent demotions to the existing Metal stats/probe reporting.

---

## 3. Files and ownership

### New

- `rpcs3/Emu/RSX/MTL/MTLStreamSnapshotPolicy.h`
  - Pure policy: snapshot key, candidate observation/promotion state,
    windowed invalidation/demotion, LRU victim selection, cap calculation and
    span/host-page helpers. No Metal types, no device, unit-testable.
- `rpcs3/Emu/RSX/MTL/MTLStreamSnapshot.h`
  - `stream_snapshot_key`, `stream_snapshot`, `stream_snapshot_cache`
    declarations. The cache owns page refcounts, key map and LRU order.
- `rpcs3/Emu/RSX/MTL/MTLStreamSnapshot.cpp`
  - Cache implementation: lookup, observe/promote, fault/range invalidation,
    LRU eviction, `begin_frame`, `shutdown`; all Metal allocation/freeing and
    `vm::_ptr` copies happen on the RSX thread.
- `rpcs3/tests/test_rsx_metal4_stream_snapshot.cpp`
  - Hardware-independent policy/cache tests with fake allocation/protection
    callbacks.

### Existing wiring

- `rpcs3/Emu/RSX/MTL/MTLMemoryLedger.h`
  - Add `stream_snapshot` before `count`; add `"stream-snapshot"` to
    `mem_class_name`.
- `rpcs3/Emu/RSX/MTL/MTLFrameResources.h`
  - Add `stream_snapshot_cache snapshots;` to `frame_resources`, beside the
    vertex cache.
- `rpcs3/Emu/RSX/MTL/MTLGSRender.h`
  - Extend `vertex_upload` with the selected snapshot's persistent stream
    resource id and offset (or an explicit flag + resource id) so the encode
    binds the snapshot view instead of the ring view.
- `rpcs3/Emu/RSX/MTL/MTLGSRender.cpp`
  - `on_init`: `snapshots.init(resources, memory_ledger::get().recommended())`
    after resources exist.
  - `open_frame`: `snapshots.begin_frame(frame_serial)` after `recorder`
    opens the frame successfully.
  - `on_shutdown`: after the published frame is withdrawn and the recorder is
    drained, `snapshots.shutdown()` before `resources.shutdown()`.
- `rpcs3/Emu/RSX/MTL/MTLDrawEmit.cpp`
  - `stage_vertex_upload`: snapshot lookup before ring reservation; on a hit
    skip persistent ring `alloc` and persistent copy; on a miss use the
    existing ring path and record the candidate/observation.
  - `encode_subdraw`: continue binding `stage.persistent_stream_id`, which is
    either the ring view id or the snapshot view id.
- `rpcs3/Emu/RSX/MTL/MTLSync.cpp`
  - `on_access_violation`: write fault invalidates snapshot pages before the
    texture-cache path; drain the offloader deferred path consistently.
  - `write_barrier`: invalidate snapshot range after the surface/vertex cache
    invalidation.
- `rpcs3/Emu/RSX/MTL/MTLGSRender.cpp`
  - `on_invalidate_memory_range`: invalidate snapshot range for every cause;
    use `release_preserving` for unmap/fault-range releases.
- Surface/render-target setup boundary (in `MTLSurfaceCache.cpp` /
  `MTLGSRender.cpp` where a guest range becomes a GPU-written surface):
  invalidate overlapping snapshots before the GPU write is ordered.
- `rpcs3/CMakeLists.txt`
  - Add the new test beside the other Metal tests.
- `rpcs3/Emu/CMakeLists.txt`
  - Add `RSX/MTL/MTLStreamSnapshot.cpp` to the Metal sources.

---

## 4. Data model

```cpp
struct stream_snapshot_key
{
    u32 guest_address;
    u32 length;
    u64 contract; // conversion/layout signature; index/surface contract later
};

struct stream_snapshot
{
    stream_snapshot_key key{};
    MTL::Buffer* buffer = nullptr;
    MTL::Texture* view = nullptr;   // R8Uint texture-buffer view over buffer
    u64 offset = 0;
    std::atomic<bool> valid{false};

    u64 last_used_frame = 0;
    u32 stable_frames = 0;
    u64 probation_fingerprint = 0;
    u64 last_seen_frame = 0;

    u32 invalidation_count = 0;
    u64 first_invalidation_frame = 0;
    bool permanently_demoted = false;
    bool promoted = false;
};
```

`view` is the `R8Uint` texture-buffer view over the snapshot buffer, matching
`stream_ring`'s `make_stream_view`, because the vertex shader binds the
persistent stream as a texture buffer by `MTL::ResourceID`. The vertex layout
descriptor uses `snapshot.offset` as the persistent base. Store `u64
gpu_resource_id`/`gpu_address` or the view pointer only as needed by the
binding path; keep the view owned by the snapshot and retired with it.

The cache keeps:

- `std::unordered_map<stream_snapshot_key, std::unique_ptr<stream_snapshot>,
  hash> m_entries;`
- `std::unordered_map<u32, std::vector<stream_snapshot*>> m_page_entries;`
- `std::unordered_map<u32, u32> m_page_refs;`
- `u64 m_charged = 0;` (or read `memory_ledger::get().total(mem_class::stream_snapshot)`)
- a mutex protecting entries/page refs for guest-thread invalidation and
  RSX-thread lookup/promotion; never hold it across Metal command encoding.

On promotion, the snapshot view is created once and retired with the buffer
through `defer_release` on eviction/demotion/shutdown.

---

## 5. Policy details (for `MTLStreamSnapshotPolicy.h`)

Constants:

- `promotion_min_bytes = 16 * 1024`
- `promotion_frames = 3`
- `demotion_invalidations = 3`
- `demotion_window_frames = 60`
- `cap_for(recommended) = recommended && recommended <= (8ull << 30) ? 64ull << 20 : 256ull << 20`
  (the review says 64 MB on 8 GB devices and 256 MB elsewhere; make the exact
  threshold comparison explicit and test both sides, including `0`/unknown
  working set)
- `max_entries` optional safety bound in addition to bytes; tests assert the
  byte cap is the governing rule.

Observation rules:

1. Observation is keyed by `(guest_address, length, contract)`.
2. A frame is identified by the RSX frame serial. Only the first observation
   of a key in a frame advances `stable_frames`; repeated draws in the same
   frame leave it unchanged.
3. If `last_seen_frame + 1 != current_frame`, the run broke:
   `stable_frames = 1`, recompute fingerprint.
4. While probationing, compute a content fingerprint over the guest range (and
   contract) and compare with `probation_fingerprint`; a change resets
   `stable_frames = 1` and stores the new fingerprint.
5. When `stable_frames >= 3` and `length >= 16 KiB` and the key is not
   permanently demoted: attempt promotion. On success set `promoted = true`,
   `valid = true`; on failure keep it invalid and count the miss.
6. A `valid` hit updates `last_used_frame`; it does not hash or copy.
7. Invalidation clears `valid`, resets `stable_frames = 0`/`probation_fingerprint = 0`,
   and records an invalidation at `current_frame` only if the snapshot was
   `valid` (or had an active hold). If the count reaches 3 within a 60-frame
   inclusive window, set `permanently_demoted = true`; a demoted entry uses the
   ring and never re-protects. Check the boundary at exactly 60 frames in tests.
8. Eviction/LRU: when adding a promoted snapshot would exceed the cap, evict
   entries with the smallest `last_used_frame` (never the entry being promoted
   unless no other choice) using `defer_release`; charge/decharge the ledger
   class for each buffer. Keep invalid entries reusable by key until eviction,
   but they count toward the cap if their buffer is still allocated.
9. `begin_frame(frame)` advances the clock and drives expiry/probation
   bookkeeping; `shutdown()` invalidates and releases every page hold and
   retires every buffer/view.

Copy/protection order (promotion):

1. Compute the guest range's host page range.
2. `host_page_protection().acquire(pages, ro)`;
   `rsx::mm_flush(pages.start)` to force it before reading.
3. Copy the guest bytes synchronously through `vm::_ptr`. If a read faults into
   an existing texture/render-target hold, existing fault handling flushes it;
   re-read only after the fault path returns.
4. If the copy succeeded, `valid.store(true, release)`. If it faulted/failed,
   release the page hold and leave `valid == false`.

Promotion must not run while encoding a pass in a way that can split it; the
vertex stage runs before the draw pass opens, matching the current upload
ordering.

---

## 6. Vertex integration (first consumer)

In `stage_vertex_upload`:

- Keep the existing `cacheable` condition
  (`required.first`, vertex cache enabled, one interleaved block, not
  `inlined_array`).
- Compute the raw span with `draw::vertex_block_span`. If the span is valid,
  length is `required.first` (the existing memory requirement for that one
  block), and the snapshot probe is enabled, build the snapshot key using the
  layout/contract signature.
- Before any ring allocation:
  - `lookup(key, frame_serial)` → if valid: set `persistent_base = snapshot.offset`
    (0), use the snapshot view's `gpuResourceID` as the persistent stream id,
    skip persistent copy; still stage the volatile ring as today; still fill
    `layout_data` with the snapshot offset and current volatile base.
  - otherwise: existing ring path and `vertex_cache` behavior; then
    `observe_candidate(key, guest_span, contract, current_frame, bytes)`; if
    promotion succeeds in this observation, use the promoted snapshot for this
    draw (or promote after the ring copy and use it next draw, whichever keeps
    the staging result explicit; the simplest is: look up, if miss stage via
    ring and record the observation; promotion may complete at the end of
    observation and fill the buffer for the next frame).
- `vertex_upload` carries the persistent stream resource id and base used; no
  new argument-table slot.
- The existing `write_vertex_data_to_memory` is not used for promotion; the
  synchronous `vm::_ptr` copy is only for the one-block raw span. Do not
  change the ring path's upload semantics.

Cursor: index buffers and surface loads are follow-up consumers after the
vertex path is measured; their keys must cover source/destination strides,
format/decode contract and index mode exactly like the vertex contract. They
are not part of the first implementation slice.

---

## 7. Invalidation wiring details

- `MTLSync::on_access_violation` (write only):
  1. `frame->snapshots.invalidate_write_address(address, frame_serial)` under
     the cache mutex, clearing every entry on the faulting host page and
     releasing the cache's page hold once (use `mm_flush(address)` where
     needed; the existing `rsx::mm_flush(address)` already runs at the top of
     the RSX fault handler).
  2. Continue with the existing texture-cache invalidation and ZCULL handoff.
  3. Return handled if the texture cache handled it, or if the snapshot cache
     invalidated the page and the effective protection is now `rw`; do not
     claim handling for a page still held by another client.
- Deferred offloader fault: when the RSX thread drains the queued request or
  `on_invalidate_memory_range` is delivered, invalidate the same page/range;
  do not leave the early-return path without snapshot invalidation.
- `MTLSync::write_barrier`: `snapshots.invalidate_range({address, length})`
  after cache/vertex-cache invalidation.
- `MTLGSRender::on_invalidate_memory_range`: invalidate snapshot range for
  every cause; for `unmap`, pass the fault range to
  `release_preserving`; never reset the shared table.
- Surface/render-target install: invalidate overlapping snapshot entries before
  a GPU write can make the guest bytes stale; verify the exact hook in
  `MTLSurfaceCache` / attachment preparation and add a test around the policy
  invalidation boundary.
- `shutdown`/eviction: release only this cache's holds; other owners' holds in
  the shared table must survive.

---

## 8. Tests to add

New `rpcs3/tests/test_rsx_metal4_stream_snapshot.cpp` (pure, fake backend):

1. Promotion needs 3 consecutive frames, >= 16 KiB, and unchanged content; a
   frame gap or content change resets the counter.
2. Ranges below 16 KiB never promote.
3. Valid lookup does no hash/copy/ring allocation and returns the snapshot
   binding; invalid lookup reports ring and restarts probation.
4. Promotion order is protect `ro` → flush → copy → `valid`; a copy/protection
   failure leaves invalid and releases any acquired holds.
5. Write invalidation clears `valid`, keeps the buffer allocated, and releases
   all shared page holds.
6. Two snapshots sharing a host page are both invalidated by one write fault;
   effective protection returns to `rw` when no other owner holds it.
7. Snapshot `ro` hold under a texture `no` hold stays `no`; releasing the
   snapshot leaves `no`; releasing the texture returns `rw`.
8. Unmap invalidation uses `release_preserving` and does not call the apply
   callback for uncommitted/removed pages.
9. 3 invalidations within 60 frames permanently demote; outside-window and
   boundary-at-60 cases are pinned; demoted entries never re-protect.
10. LRU evicts oldest `last_used_frame` first and enforces the 64 MB (<= 8 GB)
    and 256 MB (> 8 GB) caps, charging `mem_class::stream_snapshot`.
11. `shutdown` releases every cache hold without resetting the shared table;
    other clients keep their holds.
12. Default-off gate performs no allocation, protection, copy or invalidation;
    allocation/protection failure falls back to the ring.
13. Shared-page fault-handled semantics: no `true` while another hold keeps
    the page protected.

Extend:

- `test_rsx_metal4_memory_ledger.cpp`: `"stream-snapshot"` name and accounting.
- `test_page_protection_table.cpp`: `release_preserving` with uncommitted
  ranges/overlaps.
- `test_rsx_metal4_draw_stages.cpp` if a pure span/layout-signature helper is
  added there.

---

## 9. Ordered implementation checklist

1. Add `mem_class::stream_snapshot` and its ledger test.
2. Add `MTLStreamSnapshotPolicy.h` with pure key/observation/demotion/cap/LRU
   helpers and unit tests.
3. Add `MTLStreamSnapshot.{h,cpp}` implementing cache, fakeable allocation/view
   retirement, page refcounts, lookup/promotion/invalidation and tests.
4. Wire `frame_resources`, `on_init`/`open_frame`/`on_shutdown`, and CMake.
5. Integrate persistent vertex staging in `stage_vertex_upload`/`encode_subdraw`
   behind `probe::variant("stream-snapshot")`.
6. Wire all invalidation hooks: write barriers, access violations (including
   deferred offloader), range invalidations/unmap preserving, surface/setup
   write boundary.
7. Add stats counters and verify default-off is a no-op; run focused tests.
8. Run full `build-tests/bin/rpcs3_test`, scrub `check --prose`, `parity`, and
   diff whitespace checks before commit.

---

## 10. Static audit record (2026-12-28)

The three open audit items from section 9 were checked against the current
tree. The probe gate stays default-off until a device run confirms the
counters.

- **Guest writer paths.** PPU, SPU and raw CPU stores go through the same guest
  mapping and the pages the shared table protects. The ARM64 fault path in
  `Utilities/Thread.cpp` sends any CPU thread's write violation to
  `rsx::g_access_violation_handler`, which calls
  `MTLGSRender::on_access_violation`; a snapshot hold is cleared there before
  the texture-cache path runs. SPU DMA copies use the same mapping, so a write
  to a held page takes the same fault instead of bypassing protection. NV0039
  copies are host-side and already call `write_barrier`, which now invalidates
  snapshots. The audit also found three non-faulting GPU writes that needed
  their own invalidation: GPU label copies (the 4-byte label range is dropped
  before the label is staged), Metal transfer destinations (both the GPU path
  and the CPU fallback drop the destination range), and render-target install
  (already invalidated in `reconcile_render_targets`, and a page another client
  holds at `no` access now blocks promotion instead of being overridden).
- **Vertex contract.** The snapshot is the raw contiguous guest span returned
  by `draw::vertex_block_span`; the bytes copied depend only on the span
  address, its length and the guest contents. Attribute type, size and offset
  are converted from the live vertex-array registers into the per-draw layout
  descriptor, not baked into the copied bytes. The contract still hashes the
  block stride, base offset, single-vertex flag and each location's index,
  modulo flag and frequency, so a different block layout never shares a key.
  The snapshot base offset is always zero and the live layout data supplies the
  per-attribute offsets relative to it.
- **Surface/render-target install.** A colour or depth attachment installation
  invalidates overlapping snapshots after the surface store resolves the
  target. The shared table makes an existing texture `no` hold win over a new
  snapshot `ro` hold.
- **Fixes from the audit.** The concrete `protect_ro` now checks every page in
  the acquired run, not only the first, and releases its own `ro` hold when a
  page stays blocked by another client. Without this a failed promotion could
  leave an unmatched read-only hold behind. The policy tests now mirror that
  backend rule, cover a blocked later page and cover promotion delayed until
  the other hold is released. Stats now report snapshot copies, evictions and
  demotions beside hits, misses, promotions and invalidations.

Remaining before removing the probe gate: a device run with
`MTL_PROBE_VARIANT=stream-snapshot` that confirms hits grow, promotions stay
bounded by the cap, invalidations match guest writes, and no pass or image
regression appears. Other Review XII steps remain gated on device measurements
or native-tier work: step 18 on pass-break counters, step 21 on the executed
region histogram, step 22 on the native-tier fault path, and step 23 on the
release/device validation.
