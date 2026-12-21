# Pipeline Benchmarks

Results from `src/pipeline/benchmarks/pipeline_benchmark.cpp` — a synthetic
1M-shape single-macro LEF (10% PINs / 90% OBS, alternating M1/M2 layers and
RECT/POLYGON/PATH geometry). Run with:

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DENABLE_COVERAGE=OFF
cmake --build build --target pipeline_benchmarks
./build/pipeline_benchmarks --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
```

`ENABLE_COVERAGE` is a cached CMake option — always pass it explicitly as
`OFF` when reconfiguring for a benchmark (see CLAUDE.md's Coverage gotcha).
Machine: 10-core Apple Silicon Mac (macOS), Clang.

## 2026-08-03 — 4-stage pipeline (generate → viewport/size-filter → resolve view layers → layer-visibility-filter)

Commit: `71f9acd`

| Stage                         | Mean     | cv    |
| ----------------------------- | -------- | ----- |
| `generate_shapes`             | 46.9 ms  | 0.58% |
| `filter_by_viewport_and_size` | 4.50 ms  | 1.31% |
| `resolve_view_layers`         | 1.89 ms  | 0.56% |
| `filter_by_layer_visibility`  | 0.825 ms | 1.01% |
| `run()` (all 4 stages)        | 55.7 ms  | 0.39% |

`resolve_view_layers` as its own stage _after_ the viewport/size filter
pays the layer-lookup cost on only the ~25% of shapes that survive
culling — an earlier design resolving during `generate_shapes` measured
~46% slower. `generate_shapes` is ~84% of `run()` and the natural
optimization target if pipeline throughput ever needs to improve.

## 2026-08-03 — PipelineCache: cascading per-stage caching (later merged into Pipeline, see below)

Added a `PipelineCache` wrapping the four stages with cascading
last-seen-input comparison. v1 chained `resolve_view_layers`'s validity to
the viewport filter's, so it re-ran on every pan/zoom despite depending
only on `AbstractId`; v2 decoupled it (key: `AbstractId` alone), trading
+42ms cold-start (`resolve_view_layers` now runs on the full 1M shapes
instead of the ~250K viewport-filtered survivors) for -1.7ms on every
subsequent pan/zoom frame:

| Scenario                        | v1                          | v2       |
| ------------------------------- | --------------------------- | -------- |
| No change (steady state)        | ~0 ms                       | ~0 ms    |
| Pan-only                        | 7.83 ms                     | 6.11 ms  |
| Visibility-only                 | 0.579 ms                    | 0.614 ms |
| Cold start (fresh, one `run()`) | 55.7 ms (uncached baseline) | 97.7 ms  |

Investigated why `resolve_view_layers` on the full 1M set (40.3ms) is far
more than 4x the 250K-subset cost (1.88ms) despite both lookups being
O(1) — not algorithmic; best explanation is that materializing ~1M `Shape`
copies (one heap allocation each) hits cache/TLB/allocator effects
disproportionately, the same reason `generate_shapes` itself costs
~47-50ms. Kept the v2 design: pan/zoom/select dominates real usage, so the
one-time cold-start cost is worth the per-frame win. This copy-volume
finding directly motivated merging the two stages, below.

## 2026-08-03 — PipelineCache merged into Pipeline; resolve_view_layers merged into generate_shapes

Two structural changes landed close together:

- `PipelineCache` (a separate class, cascading invalidation via
  manually-set boolean flags) was hard to read. Replaced: `Pipeline`'s
  stage methods became non-static instance methods, each owning a small
  `CachedStage<Key, Value>` member (remembers the last key/result,
  recomputes only when the key changes) and chaining to the previous
  stage internally. Pure structural change — confirmed via the full
  benchmark suite, all deltas within normal noise.
- Once merged, `generate_shapes` and `resolve_view_layers` turned out to
  always share the same cache key (`AbstractId`) and always recompute
  together — the reason they were originally split (resolving during
  generation measured ~46% slower) no longer applied, since that finding
  was for a design where viewport-filtering ran _between_ them; the
  current design always resolves on the full set regardless. Merged:
  `generate_shapes` now resolves each shape's `ViewLayerId` inline;
  `TaggedShape` is gone; pipeline is down to 3 stages.

| Benchmark               | Before (PipelineCache v2)                | After both merges |
| ----------------------- | ---------------------------------------- | ----------------- |
| `BM_Run` (cold start)   | 97.7 ms                                  | **58.9 ms**       |
| `generate_shapes` alone | ~52.6ms + ~40.3ms (two stages) ≈ 92.9 ms | **52.6 ms**       |
| Reused, pan-only        | 6.11 ms                                  | 5.91 ms           |
| Reused, visibility-only | 0.614 ms                                 | 0.587 ms          |

Cold-start dropped ~39%, and the merged `generate_shapes` costs far less
than the sum of the two stages it replaced — consistent with eliminating
one full 1M-`Shape` copy pass. Warm path unchanged, as expected.

## 2026-08-03 — render module: dbu→pixel transform + SkPicture generation

New `src/render/render.hpp`: `Renderer` adds two more `CachedStage`-backed
stages on top of `Pipeline`'s output — `transform_to_pixels` and
`build_picture` (Skia `SkPictureRecorder` draw calls).

| Benchmark                                       | Mean                                 |
| ----------------------------------------------- | ------------------------------------ |
| `BM_TransformToPixels` (isolated, ~250K shapes) | 0.715 ms                             |
| `BM_BuildPicture` (isolated, ~250K shapes)      | 1.43 ms                              |
| `BM_Render` (pipeline + render, cold)           | 62.0 ms (+2.5ms over pipeline-only)  |
| `BM_RenderReused_PanOnly` (warm)                | 8.56 ms (+2.75ms over pipeline-only) |
| `BM_RenderReused_NoChange`                      | ~0 ms                                |

**Threading decision, backed by these numbers**: warm/interactive path is
8.56ms at 1M shapes, comfortably under a 60fps/16.6ms budget — no case for
a background thread yet. Single-threaded stays the right choice until a
future benchmark (larger data, real text rendering, actual rasterization)
shows otherwise.

## 2026-08-03 — Pipeline groups by ViewLayerId (bottom-up draw order) + Terminal text labels

- `filter_by_layer_visibility`/`run()` now return `std::map<ViewLayerId,
vector<RenderedShape>>` instead of a flat vector — checks visibility
  once per distinct ViewLayerId, and map iteration order gives correct
  bottom-up draw order for free (`ViewLayerId`'s ordering, via `Id<Tag>`'s
  new `operator<=>` added to `cmg`'s template, matches LEF-declared layer
  stacking order). `build_picture` follows suit, building each ViewLayer's
  `SkPaint` once per group instead of once per shape.
- `generate_shapes` attaches one text label per Terminal (via
  `Geometry::get_label_location`), riding on a real geometric Shape so it
  survives the viewport/size filter's bbox check.

| Benchmark                              | Before  | After   |
| -------------------------------------- | ------- | ------- |
| `BM_GenerateShapes` (1M shapes)        | 52.6 ms | 101 ms  |
| `BM_FilterByLayerVisibility`           | 0.82 ms | 2.28 ms |
| `BM_Run` (cold)                        | 58.9 ms | 108 ms  |
| `BM_RunReused_PanOnly`                 | 5.91 ms | 8.47 ms |
| `BM_RenderReused_PanOnly` (full chain) | 8.56 ms | 12.3 ms |

The `generate_shapes` regression is ~36ms of `Geometry::get_label_location`
cost (confirmed via an isolated 100K-call micro-benchmark, 356ns/call) and
the `filter_by_layer_visibility` regression is `std::map`'s per-shape tree
insert vs. a flat vector scan — both understood, not mysteries. One real
inefficiency was caught and fixed along the way (a needless per-Terminal
`std::vector<Shape>` copy), recovering ~5ms. Still comfortably under a
60fps budget (12.3ms/frame warm), so the ~2x cold-start regression wasn't
chased further.

## 2026-08-03 — One label per distinct layer, not one per Terminal

A Terminal's Shapes can span multiple physical layers (e.g. M1 and M2),
each needing its own label tied to its own `ViewLayerId`. `generate_shapes`
now buckets a Terminal's Shapes by `layer_name` instead of one combined
label per Terminal; single-layer Terminals (the common case) still get
exactly one label.

| Benchmark                       | Before | After      |
| ------------------------------- | ------ | ---------- |
| `BM_GenerateShapes` (1M shapes) | 102 ms | 106 ms     |
| `BM_Run` (cold)                 | 110 ms | 112-113 ms |

~4ms from one `unordered_map` construction per Terminal, even single-layer
ones. Not pursued further: small relative to the already-accepted
label-placement cost, and the warm/interactive path is unaffected
(`generate_shapes` is cached per-`AbstractId`, doesn't rerun on pan/zoom).

## 2026-08-04 — Merge overlapping rects/polygons within a Shape

Found visually (`render_preview` against `Nangate45_stdcell.lef`): a
Terminal Port's or Obstruction's Shape can contain several rects that
overlap _each other_ (e.g. an L/T-shaped pin), and drawing each with a
translucent fill double-painted the overlap into a visibly darker patch.
`Geometry::merge_overlapping_fills(Shape&)` unions a Shape's own
rects+polygons into a minimal non-overlapping set; paths are left
untouched. Scoped to one Shape at a time.

No measurable regression on the 1M-shape stress benchmark (every shape
there has exactly one geometry item, so the merge's fast path is a no-op).
Isolated micro-benchmark (N half-overlapping rects) to measure the actual
union cost, since the stress data can't:

| N rects | Copy alone | Copy + merge |
| ------- | ---------- | ------------ |
| 2       | 0.016 us   | 3.48 us      |
| 5       | 0.017 us   | 13.6 us      |
| 10      | 0.024 us   | 30.1 us      |
| 50      | 0.033 us   | 176 us       |

Grows slightly worse than linearly (each iterative union operates on a
result that's grown from previous ones). Real-world check: the full
`Nangate45_stdcell.lef` library (135 designs) went from 11.1ms to 30.5ms
total `generate_shapes` time combined (worst single design under 1ms) —
real cells do have some overlapping pin geometry, but not much per shape.
The dense `fakeram45_1024x32` SRAM macro was unaffected (~0.6ms either
way) — its density comes from many separate adjacent shapes, not
overlapping rects within one shape. `generate_shapes` is cached
per-`AbstractId`, so this cost is paid once per Abstract switch, not per
frame.

## 2026-08-04 — Renderer::rasterize(): SkPicture -> raw RGBA8888 PixelBuffer

Added the pixel-buffer rasterization step: `Renderer::rasterize()` turns
`build_picture`'s `SkPicture` into a `PixelBuffer` (pointer + width +
height + row_bytes), a third `CachedStage`-backed stage. Two decisions:

- **Explicit `kRGBA_8888_SkColorType`**, not `SkImageInfo::MakeN32Premul`'s
  platform-native `kN32_SkColorType` (BGRA on some platforms, RGBA on
  others) — guarantees identical bytes between the macOS dev machine and
  the Linux target.
- **Y-axis flip applied once per frame as a canvas transform** in
  `rasterize()` (not in `transform_to_pixels`, which stays unflipped) —
  dbu-space y increases upward, Skia's canvas is y-down.

**Real bug found via visual testing, not the unit tests**: a whole-canvas
flip also mirrors glyph rendering — Terminal labels came out
upside-down/mirrored ("VSS" as "SSV") in `render_preview` output. None of
the existing text tests caught this since they only scan for _any_ opaque
pixel, not a legible glyph. Fixed with a local counter-flip
(`save`/`translate`/`scale(1,-1)`/`drawString`/`restore`) around each
label's own anchor in `build_picture`, which couples that `SkPicture` to
being drawn through `rasterize()`'s specific flip for text to render
upright (documented in both methods). A reminder that pixel-level
assertions don't catch every rendering bug — occasionally looking at the
actual image still matters.

| Benchmark                                    | Result      |
| -------------------------------------------- | ----------- |
| `BM_Rasterize` (isolated)                    | 6.21 ms     |
| `BM_Render` (cold, full chain)               | 117 ms      |
| `BM_RenderReused_NoChange`                   | ~0 ms       |
| `BM_RenderReused_PanOnly` (warm, full chain) | **21.5 ms** |

**Headline finding**: the warm/interactive pan-only path went from 12.5ms
to 21.5ms (confirmed via in-session A/B, not just a cross-session
comparison) — the first time this project has _exceeded_ a 60fps/16.6ms
budget rather than stayed under it. Investigated one hypothesis (per-frame
raster-surface allocation) and ruled it out (isolated measurement: 0.25ms,
too small to explain the gap); more likely explanation is that the
isolated benchmark and the reused one aren't quite apples-to-apples (fixed
vs. varying pan value → different surviving shape counts each iteration).
Not chased further — flagged prominently here and in README's reopened
Threading question instead.

## 2026-08-07 — Pipeline::hit_test_point (UPDATES.md 7.1 mouse hover)

Unlike every stage above, `hit_test_point` isn't `CachedStage`-backed —
it's called fresh on _every_ pointer-move event (`le_set_mouse_position`
in api.cpp), against the already viewport-culled/visibility-filtered
shape set `Pipeline::run` produces, not the full 1M-shape design. The
concern this benchmark was written to settle: is bounding the candidate
set to on-screen shapes alone enough, or does per-candidate geometry cost
also need optimizing?

`BM_HitTestPoint` measures a worst-case miss (scans every visible
candidate without ever finding a hit) at the center of the stress scene's
visible viewport (`make_scene`'s own `[0, 100,000,000)` dbu range on each
axis, roughly a quarter of the design's ~250K on-screen candidates after
viewport culling and the M2-layer-hidden visibility filter).

| Version                                                            | `BM_HitTestPoint` |
| ------------------------------------------------------------------ | ----------------- |
| Naive `Geometry::contains` (no bbox pre-check)                     | 16.9 ms           |
| With a cheap bbox pre-check before `bg::within`/`path_to_polygons` | **60.0 µs**       |

Bounding the candidate set to on-screen shapes alone was **not** enough -
16.9ms/call would cap interactive hover responsiveness well below 60fps,
confirmed by direct comparison against `BM_RunReused_PanOnly`'s 9.76ms
(the cost of re-filtering the _entire_ shape set on every viewport
change) elsewhere in this file: hit-testing on every mouse pixel move was
costing _more_ than a full pipeline re-filter that only happens on
pan/zoom. Root cause: `Geometry::contains` called `path_to_polygons`
(a real Boost.Geometry buffer operation) on every visible path-shaped
candidate regardless of whether the query point was anywhere near it -
about a third of the stress design's shapes are paths.

Fix: `Geometry::contains` now checks each polygon/path's own bbox first
(a handful of integer comparisons, reusing the existing private
`bbox_of` helper) and only falls through to `bg::within`/
`path_to_polygons` if that cheap check passes - rects were already this
cheap. 280x faster, comfortably under the frame budget, so the naive
linear-scan design (bounded to on-screen shapes) stands without needing
a spatial index - confirming the plan's "benchmark before optimizing
further" approach rather than building an R-tree speculatively.

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DENABLE_COVERAGE=OFF
cmake --build build --target pipeline_benchmarks
./build/pipeline_benchmarks --benchmark_filter=BM_HitTestPoint --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
```

## 2026-08-07 — compose_with_overlays: selection-overlay picture replay scaled with selection size

Reported symptom: after a piece-level selection fix (`Pipeline::hit_test_rect`/
`draw_selected_piece_outline` now trace a selected PATH piece's _buffered_
outline via `Geometry::path_to_polygons`, not a cheap centerline halo),
interactive mouse-move/zoom/multi-select got progressively slower the more
objects were selected. First fix attempt split `build_overlay_picture`
(mouse-driven chrome: drag rect/cursor/hover) from a new
`build_selection_overlay_picture` (selected-piece outlines), so a pure
mouse move no longer _re-records_ the selection outline SkPicture. That
fix alone didn't resolve the report - added `BM_ComposeWithOverlays_
ManySelectedPieces_MouseMoveOnly` (selects N real pieces from the stress
design's own filtered output, mixed RECT/POLYGON/PATH, then measures
`compose_with_overlays` cost with only mouse position changing) to find
out why, instead of continuing to reason about it from code alone:

| Selected pieces | Before raster fix | After raster fix |
| --------------- | ----------------- | ---------------- |
| 0               | 1.37 ms           | 2.29 ms          |
| 100             | 1.59 ms           | 2.28 ms          |
| 1,000           | 1.66 ms           | 2.32 ms          |
| 5,000           | 2.56 ms           | 2.30 ms          |
| 20,000          | 6.28 ms           | 2.33 ms          |

Root cause: `compose_with_overlays` _replayed_ `selection_overlay_picture`
(`canvas->drawPicture`) on every call, regardless of whether the picture
had actually been re-recorded. SkPicture replay cost, like recording
cost, scales with the number of recorded draw ops - so even with
recording fixed, every mouse move still cost proportionally to selection
size just from re-executing thousands of already-recorded stroke/path
draw calls. Fix: added `rasterize_selection_overlay_frame`, mirroring the
existing `rasterize_frame` (design picture) pattern - the selection
overlay is now rasterized into its own cached raster image (keyed on
`{viewport_version, visibility_version, selection_version}`, no
`mouse_version`) and `compose_with_overlays` blits that image
(`SkCanvas::drawImage`, cost independent of content complexity) instead
of replaying the picture. After the fix, cost is flat regardless of
selection size (~2.3ms, matching the always-present two-image-blit
baseline) - the ~0.9ms baseline increase from 1.37ms to 2.29ms at zero
selected pieces is the fixed cost of the second full-viewport blit,
always paid now instead of a near-free empty `drawPicture` call.

This is the second time this session a "the picture-cache call count
looks right" test passed while the actual regression (replay cost, not
recompute cost) remained - a reminder that `CachedStage` call-count
assertions only prove _recomputation_ was avoided, not that _replay_ of
whatever's cached is cheap; when what's cached is an `SkPicture` rather
than a flat buffer, replay cost still needs its own reasoning (or
benchmark) before assuming a cache hit means "cheap."

## 2026-08-07 — Scene::select(): O(N²) dedup scan, not the overlay/composite cost above

The `compose_with_overlays` fix directly above did not resolve the user's
reported symptom ("many seconds of delay" moving the mouse after
selecting many shapes) - a clear sign the real cost was somewhere neither
of the two overlay fixes had touched, since both were millisecond-scale
and the report was multi-second. Asked to actually profile rather than
keep guessing: a benchmark exercising the real repro end-to-end
(`le_read_lef` the stress LEF, `le_fit_scene`, then a full-viewport
`le_mouse_down`/`le_mouse_up` drag-select, added as
`BM_RefreshSelectedObjects_ManySelectedPieces`) ran for **7+ minutes**
without completing what should be a sub-second setup step - had to be
killed. Root cause: `Scene::select()`'s dedup (`src/scene/scene.hpp`)
scanned the _entire current selection_, doing a full structural
rect/polygon/path comparison (`same_piece`) against every existing entry
sharing the candidate's origin, on every single insert. The stress-test
LEF's ~900,000 obstruction shapes all share **one** `ObstructionId`
origin (one `OBS` block), which is exactly the worst case for this: every
`select()` call during a big drag-select scans against _every previously
selected piece_, since they all share that one origin and the existing
origin-mismatch short-circuit never fires. `le_mouse_up`'s drag branch
(`src/api/api.cpp`) calls `scene.select()` once per enclosed piece, so a
drag enclosing M pieces cost O(M²) `same_piece` calls - and ran inside the
handle-wide mutex, blocking everything else for however long it took.

Fix: replaced the linear scan with a signature-bucketed index
(`piece_signature()` - a hash consistent with `same_piece`'s existing
equality, `selection_index_` - `std::unordered_multimap<size_t /*sig*/,
size_t /*index*/>`), so dedup only compares against the small bucket of
pieces that could plausibly match, not the whole selection. Isolated
benchmark (`BM_SceneSelect_ManyPiecesSameOrigin` - N distinct pieces
sharing one synthetic origin, timing only the `select()` loop, not LEF
parsing or `hit_test_rect`):

| N pieces | Before (O(N²)) | After (O(N) average) |
| -------- | -------------- | -------------------- |
| 1,000    | 2.38 ms        | 0.073 ms             |
| 5,000    | 58.5 ms        | 0.413 ms             |
| 20,000   | 930 ms         | 1.71 ms              |

544x faster at 20,000 pieces, and the "before" column's growth
(~24.6x time for 5x items, ~15.9x time for 4x items) confirms the
quadratic behavior directly, not just asserted from reading the code.
`items_per_second` after the fix stays flat (~12-13M/s) across all three
sizes, confirming O(1) average per call, not just "faster."

A second, independent, additive cause was found the same investigation:
the Flutter frontend (`frontend/lib/providers/le_provider.dart`)
unconditionally rebuilds its entire selected-object list - several FFI
calls per selected object - on _every_ mouse-move event, regardless of
whether the selection changed. Fixed by exposing `Scene::selection_version()`
through the C API (`le_selection_version`) so the frontend can skip that
rebuild when nothing selection-related has actually changed since the
last check - not benchmarked in isolation the same way (Dart/FFI-side,
not something GoogleBenchmark measures), verified instead by rebuilding
the app and reproducing the original repro.

(A separate incremental-refresh design was attempted on top of this - a
`le_selected_object_signature` per-entry comparison token letting the
frontend diff old vs. new selection instead of always rebuilding fully -
but was reverted: it added real complexity across three layers (C API,
FFI bindings, Dart) without addressing the actual remaining bottleneck,
which turned out to be entirely different - see below.)

## 2026-08-07 — build_picture's dead whole-object selection-outline pass

Even after both fixes above, the reported symptom persisted: selecting
more than a handful of objects was slow, and stayed slow adding just one
more object to an already-large selection - not explained by either
prior fix (`Scene::select()` was already confirmed O(1) average; the
Dart-side refresh gate only helps _unchanged_ frames, not actual
selection changes). Asked directly to profile rather than keep
hypothesizing, and to justify prior claims about where time was going
(none of which had been profiler-verified) - used three independent
methods, escalating in rigor:

1. **Isolated GoogleBenchmark**, `BM_BuildPicture_WithLargeSelection` (a
   selection of N pieces populated once, then `build_picture` called
   repeatedly): 3.95 ms (N=0) -> 12.9 ms (N=1,000) -> 64.5 ms (N=5,000) ->
   64.3 ms (N=20,000, plateaus - ran out of distinct candidates to
   select). ~16x slower at 5,000 selected than 0.
2. **macOS `sample`** (statistical call-stack sampler, no source changes)
   attached to a Release build running that same benchmark: of 6,245
   samples inside `build_picture`'s recompute call, 5,630 (90%) landed
   directly in the lambda's own _inlined_ code, vs. only ~321 total for
   the separately-visible `draw_group` (the actual per-shape drawing
   work) - and 272 samples specifically in `std::variant`'s equality-
   dispatch machinery, the one piece of evidence that survived inlining
   and pointed concretely at `SelectionRef == SelectionRef` comparisons.
3. **Same benchmark, Debug build** (no inlining, so every function keeps
   its own call-tree frame) - removed all ambiguity: `Scene::
is_selected_as_whole_object` (`scene.hpp:552`) accounted for 1,056
   samples in one call-tree branch alone, ~30x more than `draw_group`
   (~35) and ~100x more than `Scene::select` (~9) in the same branch -
   with `find_if.h:24-25` (the linear scan inside it) and
   `scene.hpp:554` (the comparison lambda) as its own direct children.

Root cause: `build_picture`'s whole-object selection-outline pass (drawn
once per _visible_ `PixelShape`, gated on `Scene::is_selected_as_whole_object`

- itself a linear scan of the _entire current selection_) was O(visible
  shapes \* selection size), and reran on every selection change since
  `selection_version()` was part of `build_picture`'s cache key. It was
  also provably dead: `api.cpp`'s `le_mouse_up` only ever calls
  `Scene::select()` with a piece (confirmed by grep, both call sites), so
  `is_selected_as_whole_object` could never return true through the public
  API - this was pure wasted cost with no possible visual effect.

Fix: removed the whole-object pass, `Scene::is_selected_as_whole_object`,
and `draw_selection_outline` entirely (all otherwise unused). Since
`build_picture` no longer has any selection-dependent content at all,
also dropped `selection_version()` from its cache key and
`rasterize_frame`'s (kept in sync by hand, per their documented
invariant) - a selection change no longer invalidates either.

| N pieces selected | Before  | After   |
| ----------------- | ------- | ------- |
| 0                 | 3.95 ms | 4.02 ms |
| 1,000             | 12.9 ms | 4.02 ms |
| 5,000             | 64.5 ms | 3.99 ms |
| 20,000            | 64.3 ms | 4.00 ms |

Flat regardless of selection size. Re-profiled with `sample` after the
fix as a final check, not just re-benchmarked: neither `build_picture`'s
lambda nor any selection/variant-comparison symbol appears anywhere in
the post-fix profile at all - the hot functions are now legitimate
per-shape Skia drawing work (`SkPaint`, `SkPathData`, `SkMatrix`) and
one-time LEF parsing setup, exactly what should be there.

## 2026-08-07 — cmg-generated to_string/to_properties/operator<< took their struct by value

Reported: the slowdown was still reproducible selecting Obstruction
pieces specifically, never Terminal pieces - a real clue, not a red
herring. The user's own hypothesis (too many shapes embedded in _one_
Obstruction, not too many selected pieces) was correct. Root cause:
`cmg` (the schema code generator, `/Volumes/Docking/Projects/synthosilicon/cmg`)
generates `to_string`/`to_properties`/`operator<<` for every schema
class taking the struct _by value_
(`cmg/templates/indexed_pools/struct_hpp_j2.py`). Invisible for small
classes, but `ObstructionData::shapes` (`std::vector<Shape>`) is an
_embedded_ struct field, not pool-referenced like `TerminalData`'s ports
(fetched separately via `Root::get_terminal_ports`) - so every call to
`le::to_properties(*obstruction)` (`api.cpp`'s
`build_selected_object_properties`, called on every property fetch for
any selected Obstruction piece) deep-copied the whole `shapes` vector
just to read a couple of fields.

Isolated benchmark (`BM_ToPropertiesObstructionCopyCost`) against the
real stress-design Obstruction (900K shapes, all under one
`ObstructionId` - the same one this whole investigation has used):

|                                           | Before  | After                                                                    |
| ----------------------------------------- | ------- | ------------------------------------------------------------------------ |
| `to_properties(ObstructionData)` per call | 29.1 ms | sub-microsecond (50M+ iterations in the benchmark's own min-time window) |

Fixed at the generator (not by hand-patching generated/, which must
never be hand-edited): changed the three signatures in `cmg`'s template
to `const T&`, none of the three bodies mutate their own copy. Fixes
_every_ schema class generically, not just Obstruction - any future
class with a large embedded field gets this for free. Regenerated via
the local `cmg` checkout (`poetry run cmg --schema ... --output
src/database/generated --export-style INDEXED_POOLS`, per the
`regen-database` skill) - `src/database/generated/` is gitignored build
output, not committed, so there's no diff to review here beyond
rebuilding/retesting.

`BM_RefreshSelectedObjects_ManySelectedPieces` - added earlier this
session to measure the full `le_selected_object_*` FFI call sequence,
but unable to complete even once until now (killed once at O(N²)
`Scene::select`, silently paying this same 29ms-per-call cost on every
run after that was fixed) - finally completed cleanly: 36.4 ms at
50,996 selected pieces, 88.5 ms at 122,333 - real remaining cost now
proportional to _actual FFI call count_ (kind + properties per selected
object), not a hidden per-call landmine.

## 2026-08-08 — PATH rendering: buffered outline + pattern fill + centerline

Reported: unselected PATH shapes on both Terminals and Obstructions
rendered as solid-colored blocks with no visible fill pattern, unlike
RECT/POLYGON on the same layer. Confirmed visually via `render_preview`
against a small hand-written LEF (PIN/OBS PATH shapes on M1) before
touching any code. Root cause: `draw_group`'s PATH branch drew an
outline-colored "border" stroke at `path.width + 2*kPathOutlineMarginPx`
directly _underneath_ a narrower pattern-shaded "wire" stroke - since a
layer's `outline_color` is also `pattern_shader`'s own tile color, that
border acted as an opaque same-color backing plate showing straight
through every transparent gap in the pattern.

Fix: `RenderedShape` (`pipeline.hpp`) gains `path_outlines` - each
path's buffered outline (`Geometry::path_to_polygons`, flat ends, miter
joins - the same buffering already used for hover/selected-piece
outlines), computed once at `generate_shapes` time. `PixelPath`
(`render.hpp`) carries the transformed result as `buffered_outline`.
`draw_group` now fills/outlines a PATH's `buffered_outline` exactly like
a real POLYGON (pattern fill, thin boundary), plus a new centerline
stroke along the path's own original polygon so it still reads as a
wire. Verified visually (border + BRICK pattern + a clearly visible
centerline, confirmed by rendering a large single path in isolation) and
via new pixel-level regression tests.

**Performance, measured, not assumed** - `Geometry::path_to_polygons`
costs ~768ns/call in isolation (`BM_PathToPolygonsSingleCall`), so
computing it once per path at `generate_shapes` time (cached per-
AbstractId, not per-frame) rather than in `transform_to_pixels` (reruns
every pan/zoom) was the deliberate design choice - confirmed by checking
each stage's own cache key before choosing where this goes, not assumed.

Two real regressions were found via benchmarking that the design above
didn't anticipate, both against a clean "before this session's PATH
work" baseline (`git stash` on `pipeline.hpp`/`render.hpp` only, same
machine/session state, `--benchmark_min_time=8-10s` for a stable
reading - the first attempt at this comparison used the default ~1s
min-time and only 3-8 iterations, which gave wildly unstable numbers
ranging 43-173ms for the same benchmark on the same code; only the
long-running, ~1700+-iteration numbers below should be trusted):

| Benchmark                                    | Before  | After   |
| -------------------------------------------- | ------- | ------- |
| `BM_GenerateShapes` (1M shapes, cold)        | 137 ms  | 434 ms  |
| `BM_RunReused_PanOnly` (pipeline only, warm) | 10.3 ms | 11.7 ms |
| `BM_RenderReused_PanOnly` (full chain, warm) | 39.0 ms | 52.1 ms |

`BM_GenerateShapes`'s +297ms is the expected, accepted cost from point
above (~330K paths × ~768ns + overhead) - paid once per Abstract-load,
within this project's documented cold-start budget (see
`pipeline_latency_budget` memory: 1-2s is fine, spinner shown).
`BM_RunReused_PanOnly`'s +1.4ms is small and was _not_ the concerning
number it first appeared to be: `RenderedShape::path_outlines` was
originally a plain `std::vector<std::vector<Polygon>>`, and
`filter_by_viewport_and_size`/`filter_by_layer_visibility` both already
copy every surviving `RenderedShape` wholesale on every pan/zoom (an
existing pattern, not new) - that plain vector made each such copy
meaningfully heavier, wrapped in `std::shared_ptr<const ...>` instead so
copying a `RenderedShape` costs an O(1) refcount bump regardless of how
much outline geometry a path-heavy `Shape` holds.

`BM_RenderReused_PanOnly`'s +13ms is real and not fully explained by the
pipeline-only number - the difference is in `Renderer`'s own stages
(`transform_to_pixels` now also transforms `buffered_outline` polygons;
`draw_group` now issues a shader-filled polygon draw plus a boundary
stroke plus a centerline stroke per path, instead of two plain strokes).
Not investigated further: this project's render pipeline was _already_
well over its 60fps/16.6ms interactive-frame budget before this change
(39.0ms warm-pan, flagged as an open question in README's Threading
section since 2026-08-04 - see the `Renderer::rasterize()` entry above),
so this doesn't cross a new qualitative threshold, and the underlying
open question (single-threaded rendering) is the same one that would
need solving regardless of this specific fix.

## 2026-08-08 — UPDATES.md item 6: single-pixel dot fallback for sub-pixel shapes

Requested explicitly with a performance number, not just an
implementation: `Pipeline::filter_by_viewport_and_size` already dropped
any shape under 1px in both dimensions at the current scale; zoomed out
far enough on a large design this could silently drop a large fraction
of shapes, making the design look emptier than it is. Added a
completely separate, parallel chain - `TinyShapeDot` /
`tiny_shapes_by_viewport` / `tiny_shapes_by_layer_visibility`
(`pipeline.hpp`), `transform_tiny_shapes_to_pixels` /
`build_tiny_shapes_picture` (`render.hpp`, one batched
`SkCanvas::drawPoints` call per `ViewLayer` group, hairline stroke width
so each point rasterizes as exactly one device pixel) - rather than
touching `filter_by_viewport_and_size`/`build_picture`/`hit_test_point`/
`hit_test_rect` at all, so "not selectable" holds by construction (tiny
dots are a different type hit-testing never sees), not by an added
exclusion check, and every existing selection-critical test stays a
valid regression guard untouched.

All numbers below use `make_zoomed_out_scene` (a new scene builder in
`pipeline_benchmark.cpp`, scale `1e-7` - the whole 1M-shape stress
design's ~200,000um extent fits inside a 2000x2000px viewport, `min_visible_dbu`
10,000um vs. the design's own ~100um max shape size), the deliberate
worst case: virtually all ~1M shapes (900K+) become tiny dots at once.
Per [[stress_lef_not_representative]], real designs don't have anywhere
near this shape density, so treat these as upper bounds, not typical
frame costs. `--benchmark_min_time=8s --benchmark_repetitions=3
--benchmark_report_aggregates_only=true`, medians reported.

Isolated per-stage cost (fresh `Renderer`/one-shot `Pipeline` call per
iteration, matching this file's existing isolated-stage convention):

| Benchmark                                                               | Time    |
| ----------------------------------------------------------------------- | ------- |
| `BM_TinyShapesByViewport` (second pass over `generate_shapes`'s output) | 4.09 ms |
| `BM_TransformTinyShapesToPixels`                                        | 1.44 ms |
| `BM_BuildTinyShapesPicture` (record only)                               | 0.43 ms |

`BM_TinyShapesByViewport`'s 4.09ms is small relative to
`BM_GenerateShapes`'s own 449ms cold cost (same stress design, same
session) - confirms the doc comment's claim that this second pass is
"cheap relative to generate_shapes itself," not just an assumption.

Full-chain warm/pan-only (one `Pipeline`+`Renderer` reused across
iterations, only `pan` changing each call - the interactive-panning
case `BM_RenderReused_PanOnly` already benchmarks at a normal scale):

| Benchmark                                                                                                                     | Time    |
| ----------------------------------------------------------------------------------------------------------------------------- | ------- |
| `BM_RenderReused_PanOnly_ZoomedOut` (design content only, `rasterize()` direct)                                               | 4.40 ms |
| `BM_ComposeWithOverlays_PanOnly_ZoomedOut_NoTinyShapes` (same content, via `compose_with_overlays`, null tiny-shapes picture) | 9.10 ms |
| `BM_RenderReusedWithTinyShapes_PanOnly_ZoomedOut` (real tiny-shapes chain)                                                    | 22.3 ms |

Read as two deltas, not one: `compose_with_overlays`'s own pre-existing
fixed overhead (rasterizing+blitting a second full-viewport surface for
the selection overlay, even when empty) already costs ~4.7ms at this
2000x2000 viewport size, regardless of tiny shapes - `9.10 - 4.40`. The
tiny-shapes feature's own marginal cost on top of that is `22.3 - 9.10 ≈
13.2ms`. The three isolated stages above only account for `4.09 + 1.44 +
0.43 ≈ 6.0ms` of that 13.2ms; the remaining ~7ms is `rasterize_tiny_
shapes_frame` (not independently benchmarkable - it's a private method,
only reachable through the full chain) actually playing back ~900K
points onto a 2000x2000 raster surface plus its own extra `drawImage`
blit in `compose_with_overlays`.

**Verdict**: real, non-trivial cost at this deliberately worst-case
density (900K simultaneous dots), consistent with this project's render
pipeline already being well over its 60fps/16.6ms interactive-frame
budget before this change (see the PATH-rendering entry above - the
same open single-threaded-rendering question applies here, not a new
one this feature introduces). Not optimized further without a
real-design report of this actually mattering - per
[[stress_lef_not_representative]], a real design's largest single-shape
population is closer to hundreds or low thousands, not 900K, so the
realistic per-pan-event cost of this feature is closer to the isolated
per-stage numbers above (a few ms) than the worst-case 13ms figure.
Revisit `rasterize_tiny_shapes_frame` (e.g. drawing dots directly into
`compose_with_overlays`'s own canvas instead of a separate cached raster
surface) if a real design's dot count and pan-frequency ever make this
show up as a reported interactive-lag complaint.

## 2026-08-08 — UPDATES.md item 8: label placement (fracture-into-rects) algorithm

Replaced `Geometry::get_label_location`'s old union+11×11-grid-search
algorithm with a fracture-into-rects one (see `fracture_into_rects`,
`geometry.hpp`): explicit `Shape::rects` are used directly as
candidates; each polygon/buffered-path is sliced into slabs along its
dominant axis (vertical cuts if wider than tall, horizontal otherwise),
each slab intersected against the polygon and approximated by its own
bbox; the largest candidate by area wins, label placed at its center.
Also fixes a latent flaw in the old algorithm for free: its last-resort
fallback could return a point outside the shape entirely (disjoint
geometry with no interior grid sample) - the new algorithm can only
return an off-shape point when the shape has literally no geometry,
since every candidate rect's center is trivially inside that rect.

**First benchmark pass showed a real regression, not assumed fine per
CLAUDE.md's rule**: `BM_GenerateShapes` (1M-shape stress design,
`--benchmark_min_time=8s --benchmark_repetitions=5`, clean `git stash`
of `geometry.hpp` only for the "before" number) went from 430ms to
743ms (+313ms, +73%) - `BM_GetLabelLocationSingleRect` (trivial, no
Boost calls) stayed at ~2ns as expected, but `BM_GetLabelLocationLShapedPolygon`
(a real 3-cut fracture case) cost ~8.2μs/call, and the stress design's
10% Terminal-PIN population includes plenty of POLYGON/PATH-based
labels, not just rects.

**Root-caused with `sample`, not guessed** (per explicit request):
built a Debug `pipeline_benchmarks`, ran `BM_GenerateShapes` in the
background with `--benchmark_min_time=30s`, sampled the running process
for 15s at a 10ms interval (`sample <pid> 15 10 -file ...`). Of 1344
total samples, 523 (39%) were inside `get_label_location`, and 457 of
those (34% of the _entire_ `generate_shapes` cost) were inside one line

- the `bg::intersection` call in `fracture_into_rects`.

Reading that call site with the profile in hand found the fix wasn't a
trade-off: with exactly 2 distinct cuts (one slab), that slab's own
strip is - by construction - identical to the polygon's whole bbox in
both dimensions, so intersecting the polygon against it is _always_ a
no-op (`bg::intersection(polygon, its own bbox) == polygon`, whatever
the polygon's actual shape) and enveloping that gives back the same
bbox already computed at the top. So `fracture_into_rects`'s early-out
was widened from `cuts.size() < 2` to `cuts.size() < 3` - an exact
simplification, not an approximation, and confirmed as such: all 367
tests (including the new fracture/L-shape tests, which specifically
exercise the real 3-cut path) pass byte-identical before and after.

Most real LEF `POLYGON` statements and any straight buffered `Path`
are already exactly their own bbox (2 cuts), so this fast path is the
common case, not an edge case - confirmed by the fix essentially
eliminating the regression entirely:

| Benchmark                                                                          | Before (old algorithm) | After (fracture, unoptimized) | After (fracture, 2-cut fast path) |
| ---------------------------------------------------------------------------------- | ---------------------- | ----------------------------- | --------------------------------- |
| `BM_GenerateShapes`                                                                | 430 ms                 | 743 ms                        | 432 ms                            |
| `BM_GetLabelLocationSingleRect`                                                    | -                      | 2.00 ns                       | 2.00 ns                           |
| `BM_GetLabelLocationLShapedPolygon` (real 3-cut case, unaffected by the fast path) | -                      | 8160 ns                       | 8293 ns                           |

Net: a behaviorally different (and, per the old algorithm's own
disjoint-geometry flaw, strictly more correct) label-placement algorithm
at effectively the same cold-start cost as before.

## 2026-08-08 — Release build: LTO tried, measured no benefit, reverted

`flutter_plugin` was switched to link `backend/build_release` (Release)
instead of `backend/build` (Debug) for the actual runtime library it
embeds (see `macos/layout_engine_plugin.podspec`) - prompted the question of
whether Release was using every reasonable optimization option, not just
CMake's own `-O3 -DNDEBUG` default (confirmed via `CMakeCache.txt` - no
LTO, no CPU-specific tuning, nothing custom beyond that default).

Tried `CMAKE_INTERPROCEDURAL_OPTIMIZATION` (LTO, `check_ipo_supported`-
gated, Release-only) and benchmarked before/after on a clean rebuild
(`--benchmark_min_time=8s --benchmark_repetitions=5`, confirmed `-flto=thin`
actually present in `compile_commands.json`/`link.txt` before trusting
the numbers):

| Benchmark                                     | Before (no LTO) | After (LTO) |
| --------------------------------------------- | --------------- | ----------- |
| `BM_GenerateShapes`                           | 423 ms          | 421 ms      |
| `BM_Render` (full cold chain)                 | 467 ms          | 470 ms      |
| `BM_RenderReused_PanOnly` (warm, interactive) | 53.9 ms         | 54.1 ms     |

All three within noise - no measurable benefit. In hindsight this tracks:
most of this project's hot path (`geometry`/`pipeline`/`scene`/
`view_style`) is already header-only, so a single translation unit
including those headers directly (as every benchmark/caller here does)
already gives `-O3` full visibility into the same code LTO would
otherwise expose across a real library boundary - there's little
cross-TU boundary left in the actual hot paths for LTO to optimize
across. The one real compiled-library boundary on the render path
(`Renderer`'s own methods, `render.cpp`) mostly calls into prebuilt
Skia, which wasn't itself built with LTO, so it's unreachable by this
project's LTO flag either way.

**Reverted** - per this project's own rule, no measured benefit doesn't
justify the added build time. Release stays plain `-O3 -DNDEBUG`. Revisit
if a future profile shows real time inside a genuine cross-library-
boundary call this project's own code owns (not inside Skia), or
consider `-march=native` instead (untried - more likely to show a real
difference for tight numeric loops, at a real portability cost: ties the
binary to the building machine's specific CPU).

## 2026-08-10 — `Shape` pooled (TCL_EXPLORATION.md Phase 3): +~40% on `BM_GenerateShapes`, accepted

`Shape` moved from an embedded-by-value field
(`TerminalPortData::shapes`/`ObstructionData::shapes`, plain
`std::vector<Shape>`) to a pooled, `Root`-addressed class with its own
`ShapeId` and two parent-link fields (`terminal_port`, `obstruction`,
mutually exclusive), needed so a Tcl command can update one existing
shape (including its layer) by a stable id independent of its parent -
impossible to address that way while shapes were anonymous vector
elements. Flagged as a hot-path risk before starting (this project's own
rule: benchmark a change like this, don't assume it's free) -
`Pipeline::generate_shapes`'s two shape-collecting loops went from
iterating an embedded `std::vector<Shape>` directly (contiguous, no
indirection) to `Root::get_terminal_port_shapes(id)`/
`get_obstruction_shapes(id)` (an index lookup returning `vector<ShapeId>`)
followed by one `Root::get_shape(id)` pool lookup per shape.

| Benchmark                       | Before (embedded `Shape`) | After (pooled `Shape`)       |
| ------------------------------- | ------------------------- | ---------------------------- |
| `BM_GenerateShapes` (1M shapes) | 423 ms                    | 590 ms (mean of 5, cv 1.52%) |

A real, reproducible ~40% regression (+167 ms) on the full 1M-shape
stress design, not noise - confirms the concern was justified, not
hypothetical. **Accepted for now**: this is the cost of a capability that
was explicitly requested (stable-id shape addressing, not previously
possible at all) and `generate_shapes`'s own result is already cached
per-`AbstractId` (see `pipeline.hpp`'s own `CachedStage` comments) - this
cost is paid once per structural change to a Design, not per frame/pan/
zoom, which is where interactive responsiveness actually lives. One
partly offsetting effect measured in the same session:
`BM_ToPropertiesObstructionCopyCost` (a _different_ hot path, `api.cpp`'s
`build_selected_object_properties`) went from a fixed cost to reading
`ObstructionData` (now just one `AbstractId`, no embedded shapes vector
at all) - previously already fixed to be cheap by passing structs by
reference (see the 2026-08-07 entry above), now structurally cannot
regress back to that bug for this field, since there's no `shapes` field
left to accidentally copy.

Not optimized further in this pass - no profiling done yet to find
exactly where the extra time goes (index lookup itself vs. pointer-chasing
vs. lost cache locality from shapes no longer being contiguous in their
parent's memory). Revisit with a profiler if `generate_shapes`'s cold cost
becomes a real interactive-latency complaint, per this project's own
"benchmark before optimizing" rule - not preemptively.

## 2026-08-12 — Pipeline stage classes + VersionedStage (UPDATES.md item 16)

Confirming no regression from splitting `Pipeline`'s 5 stages into their
own classes (`GenerateShapesStage`, `FilterByViewportAndSizeStage`, etc.,
each wrapping a `VersionedStage` - the renamed, version-tracking
`CachedStage`) and switching downstream cache keys to compose via an
upstream stage's own `version()` instead of manually re-deriving its
triggers - the fix for the caching-bug _class_ the 2026-08-10 `mutation_version()`
fix (see TCL_EXPLORATION.md) needed 9 hand-touched cache keys to patch.

True A/B via `git stash` (pipeline.hpp/pipeline_test.cpp only, same
machine/session, same 1M-shape stress design):

| Benchmark                       | Before (one class, hand-written keys) | After (per-stage classes, version() composition) |
| ------------------------------- | ------------------------------------- | ------------------------------------------------ |
| `BM_GenerateShapes` (1M shapes) | 652 ms (mean of 3, cv 5.61%)          | 644 ms (mean of 3, cv 7.47%)                     |
| `BM_FilterByViewportAndSize`    | 18.1 ms (cv 0.68%)                    | 18.1 ms (cv 1.08%)                               |
| `BM_FilterByLayerVisibility`    | 4.58 ms (cv 1.26%)                    | 4.63 ms (cv 2.60%)                               |
| `BM_Run` (cold)                 | 595 ms (cv 0.29%)                     | 590 ms (cv 0.81%)                                |

Statistically indistinguishable - every "after" number falls inside the
"before" number's own run-to-run noise band, in both directions. Both
sets are elevated versus this file's own historical baselines (e.g.
~430-449 ms `BM_GenerateShapes` from earlier 2026-08 sessions) - a
session-wide effect (background system load, not this change: the _before_
number is equally elevated) rather than a regression, confirmed by
comparing before/after on the same loaded machine rather than against an
older session's numbers.

`BM_RunReused_NoChange` initially looked alarming (~600 ms/call, i.e. as
expensive as a cold `BM_GenerateShapes`) until checking the raw
(non-aggregated) output: `Iterations = 1` - Google Benchmark's
auto-tuner stopped after one call because it already exceeded the default
minimum measurement time, so the reported number was purely the cold
first call, never reaching a genuine cached-steady-state measurement at
all (true for _any_ implementation under this benchmark's existing
design, not something this refactor introduced). Forcing more iterations
(`--benchmark_min_time=6s`) confirms the cache genuinely works:
2,185,791,604 iterations at 0.000 ms/call.

## 2026-08-12 — Renderer stage classes + version() composition, "compose everywhere" (UPDATES.md item 16)

Same refactor as the Pipeline entry above, applied to `Renderer`'s 10
`CachedStage`-backed methods. Two differences from Pipeline's own version:

1. **8 stage classes, not 10**: `rasterize_frame`/`rasterize_tiny_shapes_frame`/
   `rasterize_selection_overlay_frame` had identical bodies (build an
   RGBA8888 surface, Y-flip, `drawPicture`, `peekPixels`) - collapsed into
   one generic `RasterizeStage`, instantiated three times, rather than
   three copy-pasted classes.
2. **"Compose everywhere" required rewriting 2 tests**, unlike Pipeline
   (where composing turned out to need zero test changes once checked).
   Several Renderer methods take an already-built value (`pixel_shapes`,
   an `SkPicture`) as an explicit parameter, and two tests
   (`BuildPictureReusesCacheUntilVisibilityVersionChanges`,
   `RasterizeReusesCacheUntilViewportVersionChanges`) deliberately reused a
   stale artifact without re-running the upstream stage, to prove
   self-sufficient staleness detection - a guarantee added specifically
   because trusting upstream freshness had already caused two real bugs
   (see `rasterize_frame`'s pre-refactor doc comment, `git log`). Chose to
   compose anyway (same call as Pipeline's own "update the tests too");
   both tests were rewritten to re-run the real chain instead of reusing a
   stale value, keeping their original assertions/semantics. Traced every
   real call site (`api.cpp`, `render_preview.cpp`, every relevant
   benchmark) first to confirm none of them actually rely on the dropped
   guarantee - see the plan file / commit message for the full writeup.

True A/B via `git stash` (render.cpp/render.hpp/render_test.cpp + the new
draw_helpers.hpp/pixel_types.hpp/stages/ files, same machine/session, same
1M-shape stress design), Release build, `--benchmark_repetitions=5
--benchmark_report_aggregates_only=true`:

| Benchmark                                                                            | Before (one class, hand-written keys) | After (8 stage classes, version() composition) |
| ------------------------------------------------------------------------------------ | ------------------------------------- | ---------------------------------------------- |
| `BM_Rasterize`                                                                       | 29.9 ms (cv 2.07%)                    | 29.2 ms (cv 0.40%)                             |
| `BM_Render` (cold, full chain)                                                       | 623 ms (cv 0.84%)                     | 622 ms (cv 0.35%)                              |
| `BM_RenderReused_NoChange`                                                           | 575 ms (cv 2.37%)                     | 570 ms (cv 0.32%)                              |
| `BM_RenderReused_PanOnly`                                                            | 569 ms (cv 0.62%)                     | 578 ms (cv 0.82%)                              |
| `BM_RenderReused_PanOnly_ZoomedOut`                                                  | 534 ms (cv 0.75%)                     | 537 ms (cv 0.87%)                              |
| `BM_RenderReusedWithTinyShapes_PanOnly_ZoomedOut`                                    | 565 ms (cv 0.18%)                     | 570 ms (cv 0.78%)                              |
| `BM_ComposeWithOverlays_PanOnly_ZoomedOut_NoTinyShapes`                              | 550 ms (cv 1.79%)                     | 544 ms (cv 0.99%)                              |
| `BM_ComposeWithOverlays_ManySelectedPieces_MouseMoveOnly` (0/100/1k/5k/20k selected) | 3.35/3.29/3.36/3.34/3.47 ms           | 3.27/3.26/3.29/3.33/3.42 ms                    |

Statistically indistinguishable across the board - every "after" number
falls inside the "before" number's own run-to-run noise band. Specifically
confirms the one real behavior change from this refactor -
`ComposeWithOverlaysStage` now calls its three `RasterizeStage` upstreams
unconditionally (to read a guaranteed-current `.version()`) instead of only
inside a cache-miss lambda, so a truly-nothing-changed repeat call now
does 3 extra cheap (already-cached, O(1) tuple-compare) calls it didn't do
before - `BM_RenderReused_NoChange` and
`BM_ComposeWithOverlays_ManySelectedPieces_MouseMoveOnly` are exactly the
benchmarks that would show this, and both stayed flat.

## 2026-08-14 — Shape-level selection (Property Viewer database-hierarchy redesign)

`Scene::SelectedObject` simplified from `{SelectionRef origin;
std::optional<Shape> piece;}` (dedup via `piece_signature`/`same_piece`, a
geometry-hash-bucketed comparison - see the 2026-08-07 entry above) to a
bare `{ShapeId shape_id;}`, dedup via a plain `std::unordered_set<ShapeId>`
- selection identity is now just "which ShapeId", no geometry comparison
at all. Release build, `--benchmark_repetitions=3
--benchmark_report_aggregates_only=true`, same 1M-shape stress design:

| N pieces | Before (geometry-hash bucket, 2026-08-07) | After (plain ShapeId set) |
| -------- | ------------------------------------------ | -------------------------- |
| 1,000    | 0.073 ms                                    | 0.027 ms                   |
| 5,000    | 0.413 ms                                    | 0.147 ms                   |
| 20,000   | 1.71 ms                                     | 0.703 ms                   |

~2.4-2.8x faster, as expected - a plain hash-set insert has no geometry to
hash or compare against a bucket. `BM_ComposeWithOverlays_ManySelectedPieces_MouseMoveOnly`
(0/100/1k/5k/20k selected) measured flat at 4.21/4.22/4.23/4.27/4.39 ms
this run (absolute level shifted vs. the 3.2-3.5 ms in the 2026-08 table
above, attributed to machine load at measurement time, not a regression -
same machine/design either way; what matters, and held, is that it stays
flat across selection size, unchanged from before). `BM_BuildSelectionOverlayPicture_ManySelectedPieces`
(100/1k/5k/20k selected, no prior baseline recorded) measured 0.84/1.75/5.34/20.1 ms -
this stage now looks up each selected `ShapeId`'s geometry from the
Pipeline's own generated `shapes` map (a `ShapeId -> RenderedShape*` hash
map built once per recompute) instead of reading a `Shape` copy stored
directly on `Scene`; not compared against a "before" number since the
lookup structure itself is new, but scales linearly with selection size
as expected, no quadratic behavior reintroduced.

## 2026-08-19 — Removed shape-merging (`Geometry::merge_overlapping_fills`)

Reverted the 2026-08-04 entry above: `merge_overlapping_fills` unioned a
Shape's own overlapping rects/polygons into a minimal non-overlapping
polygon set purely to avoid double-blended translucent fill on overlap.
Removed at the user's request - it made the rendered picture diverge from
the database's actual stored structure (rect count, kind, and index),
which became actively confusing once selection/Move became piece-granular
(UPDATES.md item 21's follow-up): a click on one raw rect could report a
"merged" polygon with no addressable index back into `Root`'s own
`rects`/`polygons`, and the render no longer matched what editing a piece
actually changed. Selection/Move already re-derive pieces against `Root`'s
raw geometry rather than trusting Pipeline's rendered output (see
`HoverTarget`'s own comment in scene.hpp) specifically because that
divergence is real for other reasons too (RECT/POLYGON/PATH ITERATE
expansion still adds render-only pieces past the raw indices) - so this
removal is a correctness/clarity win with no follow-up code change needed
there. No fill-overlap regression measured on the 1M-shape stress design
(same reasoning as the original entry: real designs rarely have deeply
overlapping same-Shape rects) or on `Nangate45_stdcell.lef`; a real
overlapping-pin macro will now show a visibly darker double-blended patch
again, an accepted, deliberate tradeoff.

## 2026-08-23 — Migration Step 3 Phase D: 1,000,000-instance hierarchical rendering

A different fixture from the 1M-*shape* one above: `src/pipeline/benchmarks/layout_stress_data.hpp`,
built directly via `Root::create_*` calls (not a DEF-text round trip - far
cheaper to construct at this scale). Matches the user's own worked
example exactly - a "sub-block" `Design` with a `Layout` containing
1,000,000 `Placement`s of a small fixed "leaf" cell (10x10um, one M1
obstruction), then a "top-level" `Design` with a `Layout` containing 4
`Placement`s of that sub-block, one per `Orientation`. Fixture setup
(building all 1,000,000 `Placement` rows) took 0.23-0.24s, not itself
part of any measured benchmark. Release build,
`--benchmark_repetitions=5 --benchmark_report_aggregates_only=true`:

| Benchmark | Mean | cv |
| --- | --- | --- |
| `BM_InstanceRenderer_BuildLayoutPicture_ColdCache_FullDepth` (picture-resolution only, no compose/rasterize, 4,000,000 leaf instances) | 87.9 ms | 2.31% |
| `BM_InstanceRenderer_RenderLayoutFrame_ColdCache_FullDepth` (full frame, first-ever render, 4,000,000 leaf instances) | 262 ms | 1.11% |
| `BM_InstanceRenderer_RenderLayoutFrame_WarmCache_FullDepth` (full frame, unchanged Scene, every cache a hit) | ~0.000 ms | 1.29% |
| `BM_InstanceRenderer_RenderLayoutFrame_ColdCache_ShallowDepth` (`hierarchy_depth=0` - every top-level placement falls back to the sub-block's own empty Abstract, no leaf recursion at all) | 6.00 ms | 3.00% |

This is the real verification `PROJECT_MIGRATION.md`'s Step 3 asked
for: picture-level caching (`InstanceRenderer`, not per-instance shape
materialization into the `RenderedShape` map) delivers roughly
constant-per-instance cost rather than scaling with the sub-block's own
internal shape count. Concretely: cold-resolving all 4,000,000 leaf
instances into cached `SkPicture`s costs ~88ms (~22ns/instance) - the
leaf's own M1 geometry is walked once (per distinct resolved picture, not
per placement) and replayed via cheap `canvas->concat()`+`drawPicture()`
dispatch thereafter; the further ~174ms in the full cold-frame number is
Skia's own per-frame rasterization walk of those 4,000,000 nested
`drawPicture` calls (expected, unavoidable per-frame cost, not a
caching gap - `RasterizeStage`'s own instance is a genuine cache hit
after the first call, hence the warm-cache number reading as ~0). The
~6ms shallow-depth floor (only 4 placements resolved, no leaf recursion
at all) is the fixed per-call cost of viewport-sized surface allocation
+ grid drawing + compose, present regardless of depth - the real
comparison point the full-depth numbers above are measured against,
confirming the ~262ms cold / ~0ms warm split is genuinely about
instance-count-driven caching, not merely "the shallow case does
nothing." Per-instance-culling (skipping an off-screen instance's own
`concat`+`drawPicture` call before it reaches Skia's own quickReject) was
deliberately not added in this phase - these numbers are the ones to
revisit before deciding whether it's actually needed.

## 2026-08-30 — HierarchyResolver rewrite onto MemoizingStage + a dynamic tbb::flow::graph

Same fixture as Phase D above (`layout_stress_data.hpp`, unmodified),
same `BM_HierarchyResolver_*` benchmark names (renamed from
`BM_InstanceRenderer_*` when `HierarchyResolver` replaced
`InstanceRenderer` - the numbers above remain the correct pre-migration
baseline for this comparison). Release build, `--benchmark_repetitions=5
--benchmark_report_aggregates_only=true`:

| Benchmark | Mean | cv | vs. Phase D baseline |
| --- | --- | --- | --- |
| `BM_HierarchyResolver_BuildLayoutPicture_ColdCache_FullDepth` | 41.0 ms | 1.64% | **~2.1x faster** (was 87.9 ms) |
| `BM_HierarchyResolver_RenderLayoutFrame_ColdCache_FullDepth` | 483-486 ms | 1.11% (time), 21-30% (CPU/items - noisy, see below) | **~1.8-1.9x slower** (was 262 ms) |
| `BM_HierarchyResolver_RenderLayoutFrame_WarmCache_FullDepth` | 0.003 ms | 1.44% | flat (was ~0.000 ms) |
| `BM_HierarchyResolver_RenderLayoutFrame_ColdCache_ShallowDepth` | 6.12-6.18 ms | 3.74% | flat (was 6.00 ms) |

This is a genuinely mixed result, reported as measured rather than
smoothed into a single "faster"/"slower" story:

- **`BuildLayoutPicture` cold-resolve got faster**, not flat-or-worse as
  anticipated going in (see the design writeup this entry accompanies).
  This fixture has only 3 distinct `NodeKey`s (the sub-block's `Layout`,
  its leaf `Abstract`, degenerate top-level dispatch) despite 4,000,000
  leaf placements, so there's no real opportunity for the new design's
  concurrent-node execution to help here - the win looks like it comes
  from the discovery pass itself: a plain `graph_->nodes.find(key)` map
  lookup per already-seen placement is cheaper than the old design's
  per-call `SynchronousStageRunner` construction inside the recursive
  walk. Not confirmed by profiling - a plausible read of the numbers,
  not a verified root cause.
- **`RenderLayoutFrame`'s cold-full-depth case got measurably slower.**
  The per-call bookkeeping this rewrite adds on top of `BuildLayoutPicture`'s
  own path - `graph_->current_generation` bumped on every top-level
  call, `discover_layout_children` walking the top layout's own
  placements a second time (once for `BuildLayoutPicture`'s own nested
  resolution during a prior warm-up-adjacent call in some benchmark
  variants, again for `render_layout_frame`'s own top-level picture),
  and `sweep_stale_nodes()`'s O(node count) scan after every call - is
  the leading suspect, but this has **not been root-caused by profiling
  in this pass**; flagged as follow-up work rather than papered over.
  The CPU/items-per-second figures for this one case carry high variance
  (21-30% cv) that the wall-clock time figures (1.11% cv) don't share -
  consistent with background system load during this run (a `Load
  Average` of 4+ was observed), not instability in the measurement
  itself; re-run in a quieter environment before treating the exact
  1.8-1.9x figure as precise.
- Warm-cache and shallow-depth numbers are unchanged within noise, as
  expected - neither path exercises the new discovery/graph machinery
  differently from the old recursive one.

**Deferred**: the design writeup for this rewrite calls for a second,
"wide" stress fixture (many distinct designs, e.g. 10,000 distinct leaf
types x 100 placements each) specifically to exercise the new design's
per-distinct-node concurrency, since this existing fixture structurally
can't (only 3 live nodes, ever). That fixture, plus a benchmark
repeatedly toggling `hierarchy_depth` to measure `sweep_stale_nodes`'s
own scan cost, were not built in this pass - the numbers above are
useful as a same-fixture before/after comparison, but say nothing yet
about the new design's actual payoff case or pruning overhead at scale.

## 2026-08-30 — TiledRasterizePictureStage: row-band-parallel rasterize for RasterizeComposePipeline's design slot

Tracy identified `RasterizeComposePipeline`'s `design_rasterize_` step as
the actual bottleneck. A per-`ViewLayerId` content split
(`BuildParallelDesignPictureStage`/`MultipleRasterizePictureStage`/
`ComposePictures`, from this same session's earlier `DesignRenderPipeline`
work) was tried and removed - it only ever reached the Abstract-view path,
since a Layout view's `design_picture` is one already-composited
`SkPicture` with no per-layer structure left to split by the time it
reaches a rasterize stage. `TiledRasterizePictureStage` splits the
*output* space instead (row-band tiles, each a separate `SkSurface` via
`SkSurfaces::WrapPixels` aliasing a disjoint row-range of the same backing
buffer - no merge/blit step needed afterward), which works on any single
`sk_sp<SkPicture>` regardless of how its content is organized, so both
view paths benefit. Same `sk_sp<SkPicture> -> RasterizedFrame` contract as
`RasterizePictureStage`, used only for `design_rasterize_` (the
content-heavy slot); `tiny_rasterize_`/`selection_rasterize_`/
`ruler_rasterize_` stay on plain `RasterizePictureStage`, where per-tile
overhead would outweigh the benefit on much lighter content.

Release build, A/B via a temporary revert of `design_rasterize_`'s own
type (`TiledRasterizePictureStage` vs. plain `RasterizePictureStage`,
everything else unchanged), `--benchmark_repetitions=5` (8 for the
noisiest case). System was under heavy, fluctuating background load
during this run (`Load Average` observed between ~7 and ~33 across
different invocations) - flagged per-row below rather than smoothed over,
since it visibly affects which numbers are trustworthy.

| Benchmark | Untiled | Tiled | Δ | Load during run |
| --- | --- | --- | --- | --- |
| `BM_RenderReused_PanOnly` (full 1M-shape content, real per-tick recompute) | 5509 ms (cv 11.76%) | 2460 ms (cv 7.56%) | **~55% faster** | ~8 → ~22 |
| `BM_HierarchyResolver_RenderLayoutFrame_ColdCache_FullDepth` (4M-placement Layout fixture) | 491 ms (cv 1.48%) | 418 ms (cv 2.91%) | **~15% faster** | ~7-9 (quiet) |
| `BM_HierarchyResolver_RenderLayoutFrame_ColdCache_ShallowDepth` | 7.17 ms (cv 18.09%) | 6.17 ms (cv 0.90%) | ~14% faster, low confidence | ~7-9 (quiet) |
| `BM_ComposeWithOverlays_PanOnly_ZoomedOut_NoTinyShapes` | 2104 ms (cv 7.58%) | 2080 ms (cv 4.89%) | flat, within noise | ~7-9 (quiet) |
| `BM_RenderReused_NoChange` (full content, no pan - mostly cache hits) | 7045 ms (cv 22.08%) | 5712 ms (cv 22.19%) | inconclusive - both too noisy | ~22 → ~33 |

- **The two reliable, load-quiet results (`PanOnly` and Layout `ColdCache_FullDepth`) both show a real win**, and both go through
  `design_rasterize_` with genuinely dense, mostly-uncullled content -
  the case this change targets. `PanOnly`'s ~55% dwarfs Layout's ~15%
  because `PanOnly` isolates the design-picture-build-and-rasterize path
  almost entirely (`FrameRenderPipeline::run()`'s own overhead is small
  next to a 1M-shape rasterize), while `RenderLayoutFrame` pays a lot of
  other cost per call (hierarchy discovery, node touch-propagation,
  `sweep_stale_nodes`) that tiling doesn't touch - see the entry above
  this one for that path's own overhead breakdown.
- **`BM_RenderReused_PanOnly_ZoomedOut` was deliberately excluded from
  this table** - after this session's earlier `DesignRenderPipeline`
  refactor, that benchmark calls `DesignRenderPipeline::run()` directly,
  which no longer rasterizes at all (`RasterizeComposePipeline` owns that
  now) - it doesn't exercise this change in either direction, and an
  earlier draft of this comparison mistakenly read its ~12% run-to-run
  delta as a regression before catching that it isn't wired to
  `design_rasterize_` any more.
- **The `_ZoomedOut` fixture that *does* reach `design_rasterize_`
  (`ComposeWithOverlays_..._NoTinyShapes`) shows no meaningful change.**
  That fixture is deliberately scaled so nearly every shape is tiny and
  dropped from `BuildDesignPictureStage`'s own output (see that
  benchmark's own comment) - there's very little picture content left to
  rasterize by the time it reaches this stage, so tiling has little room
  to help and its own small fixed overhead (N `SkSurface`/`SkCanvas`
  objects, N `parallel_for` task dispatches) roughly cancels out. Tiling
  is a real win specifically on dense content, not a universal one.
- `NoChange`/`ShallowDepth` are flagged low-confidence/inconclusive
  rather than reported as clean deltas - both ran under visibly higher
  background load (`NoChange`) or already carried high baseline variance
  before this change (`ShallowDepth`, 18% cv on its own untiled number).
  Worth re-running in a quieter environment before trusting the exact
  percentages, though the direction (faster) is consistent with every
  other result here.

Kept the change: the two load-quiet, architecturally-relevant benchmarks
both show a clear win with no correctness regressions (full 633-test
suite passes unchanged). No `SkRTreeFactory`/BBH was added to the picture
recorders in this pass (each tile's `drawPicture` still walks every
recorded op, not just the ones intersecting its own row range) - a
plausible next increment, deferred so this change stays isolated to one
variable per this project's own benchmarking convention.

## 2026-08-30 — draw_group: hairline simplification for shapes sub-pixel in exactly one dimension

`ViewportFilterStage` already drops shapes sub-pixel in *both* dimensions
(in favor of the tiny-shape-dot mechanism), but deliberately keeps a shape
sub-pixel in only *one* dimension - "a long thin wire survives even if its
width alone is sub-pixel" (that stage's own doc comment). Real routing
wires are exactly this population, and `draw_group` used to rasterize
them at full fidelity regardless: a rect got a full AA fill + outline
pass, and a path got its buffered_outline (a real `Geometry::buffer()`
polygon) filled, outlined, *and* a redundant centerline stroke on top -
three draws that all collapse to "a barely-there thin line" once the
declared width is sub-pixel. Changed `draw_group` to draw a single
hairline (`SkPaint`'s 0-width stroke - exactly 1 device pixel regardless
of the current transform) along the long axis/centerline instead, for
both the rect and path cases; `transform_shapes_to_pixel_space` also now
skips transforming a sub-pixel-width path's `buffered_outline` points to
pixel space at all, since `draw_group` will never read them for that path.

**Not exercisable by the existing 1M-shape stress fixture** -
`stress_data.hpp`'s `item_geometry` deliberately uses the same `size_um`
for both a shape's length and width, so a shape there is only ever "both
dimensions sub-pixel" (culled upstream) or "both dimensions visible" -
never the single-dimension case this change targets. Added a small,
purpose-built fixture instead (`thin_wire_group` in
`pipeline_benchmark.cpp`) - 200,000 shapes with a fixed sub-pixel width
(0.3px) and length spanning many pixels (20-40px), calling `draw_group`
directly (the one function this change touches) rather than through a
whole pipeline. A/B via a temporary `git stash` of `draw_helpers.hpp`
alone (benchmark harness unchanged in both runs). Release build,
`--benchmark_repetitions=8 --benchmark_report_aggregates_only=true`,
quiet system (`Load Average` ~3.3-3.5 throughout, both runs):

| Benchmark | Before | After | Δ |
| --- | --- | --- | --- |
| `BM_DrawGroup_ThinRects` (200K sub-pixel-width rects) | 70.6 ms (cv 1.37%) | 31.0 ms (cv 0.81%) | **~56% faster** (2.28x) |
| `BM_DrawGroup_ThinPaths` (200K sub-pixel-width paths) | 207 ms (cv 1.38%) | 62.9 ms (cv 1.93%) | **~70% faster** (3.29x) |

The path case wins more than the rect case, as expected - a rect
collapses 2 draws (fill + outline) into 1 (a line), while a path
collapses 3 (buffered-outline fill, buffered-outline stroke, centerline
stroke - each over real polygon geometry, not just a rect) into the same
1. Both numbers are clean (cv well under 2%, consistent with the quiet
system this ran on, unlike some of this session's earlier noisy runs).

**Real-world impact depends on how much of this population an actual
design has** - this synthetic fixture is deliberately 100% long-thin-wire
content to isolate the mechanism, not representative of a real design's
own mix. The user has a real Tracy-profiled fixture for this
(`frontend/tcl/aes_5x5.tcl`, run via
`frontend/scripts/profile_tcl_script.sh` against the live app) that would
give the actual real-design number; not run in this pass (would need a
full Flutter app build + GUI session unavailable in this environment) -
deferred to the user to run themselves, or a follow-up session with GUI
access. Correctness confirmed by 6 new direct `draw_group` unit tests
(`draw_helpers_test.cpp`) plus the full 639-test suite passing unchanged.
A real bug was caught while writing those tests: the path hairline
branch's first draft passed `fill` (a `kFill_Style` paint) to
`SkCanvas::drawPath`, which - unlike `drawLine`, whose own doc says
"Style is ignored, as if kStroke_Style" - honors Style, so it silently
filled a degenerate 2-point open path (drawing nothing) instead of
stroking it whenever a layer had a fill color. Fixed by copying `stroke`
(already the right style/width/dash-effect) and only swapping its color.

**Real-design confirmation** (self-reported by the user, not independently
captured/CSV-verified in this pass - see the caveat above about GUI/Tracy
access): `aes_5x5.tcl` (`hierarchy_depth=2`, `zoom -factor 0.3`) against
the live app, cold-path single frame render, **both this session's
changes together** (`TiledRasterizePictureStage` above + this hairline
simplification, not isolated per-change) - **5 s -> 1.47 s (~3.4x
faster)**. Directionally consistent with the synthetic numbers on both
entries; the exact split between the two changes' own contributions on
this specific design isn't known, since they weren't measured separately
against this fixture.

## 2026-09-01 — new fixture: `BM_HierarchyResolver_RenderLayoutFrame_ColdCache_RealDesign`

While investigating BUGS_AND_ENHANCEMENTS.md E13 (placement name labels),
a real Tracy capture of the live app rendering `aes_5x5.def` at
`hierarchy_depth=2` showed `HierarchyResolver::render_layout_frame` taking
~1.4 s cold - two orders of magnitude past
`BM_HierarchyResolver_RenderLayoutFrame_ColdCache_FullDepth`'s own ~14 ms
on this machine, despite that benchmark's fixture having 160,000x more
placements (4,000,000 vs. aes_5x5's 25 top-level instances). Not a
regression or a benchmark bug - `layout_stress_data.hpp`'s fixture (see
its own file-level comment) is deliberately built with trivial per-leaf
geometry specifically to isolate hierarchy-*node*-count scaling from real
per-shape drawing cost; it was never meant to stand in for a real dense
design, and nothing before this entry actually benchmarked that axis.

Added `real_design_data.hpp` (mirrors `layout_stress_data.hpp`'s own
singleton-fixture shape) - reads the real ISPD22 AES benchmark's NANGATE
tech/cell LEF, `design_original.def` (defines the real "aes" Layout
aes_5x5.def instances 25 times), and `aes_5x5.def` itself, from a new
`REAL_DESIGN_TEST_DATA_DIR` pointing at the repo's own `test_data/` (not
generated on the fly, unlike `stress_data.hpp`'s synthetic LEF - these are
real, already-committed fixture files). `make_real_design_scene` fits the
viewport to the real diearea and uses `hierarchy_depth=2` - the minimum
depth at which this design shows any content at all ("aes" is a real
Layout with no Abstract fallback, so depth 0 and 1 both render blank -
found the hard way while verifying E13).

Release build, `--benchmark_repetitions=5 --benchmark_report_aggregates_only=true`:

| Benchmark | Result |
| --- | --- |
| `BM_HierarchyResolver_RenderLayoutFrame_ColdCache_RealDesign` (aes_5x5, 25 real AES macro instances, `hierarchy_depth=2`) | 1287 ms (cv 9.09%) |

Consistent with both the live Tracy capture (~1.4 s) and this file's own
2026-08-30 entry's real-design confirmation (~1.47 s post-tiling/hairline
optimization, self-reported). `layout_stress_data.hpp`'s existing three
`RenderLayoutFrame` benchmarks are kept as-is alongside this one - they
still validly measure hierarchy-node-count scaling with cheap geometry, a
real and distinct concern from this new benchmark's own "real dense
design" one; folding aes_5x5 into that shared fixture instead would have
lost the pure-scaling signal entirely. Full 652-test suite passes
unchanged (this only touches benchmark-only files, not `pipelines`
itself).

## 2026-09-01 — HierarchyResolver: tolerate small scale drift instead of discarding the whole epoch (E23)

The user asked (E23) whether re-recording an `SkPicture` per zoom level
was efficient, and separately reported "a warm-cache zoom is still quite
slow." Investigation found the real bug: `HierarchyResolver::Epoch`
(`hierarchy_resolver.hpp`) included `scale` under exact `operator==`
comparison, so *any* scale change - however small - discarded the entire
per-node graph (`graph_ = std::make_unique<HierarchyGraph>()`) and every
`SkPicture` cached in it, forcing a full rediscovery/re-record of the
whole hierarchy on the very next call. In practice this meant zoom was
*never* actually warm: a real scroll-wheel/trackpad zoom changes scale by
design (`layout_engine_input.dart`'s own `kScrollZoomFactor` is a flat
10% per scroll signal, and one continuous trackpad gesture fires many of
those in quick succession).

Confirmed directly with a new benchmark
(`BM_HierarchyResolver_RenderLayoutFrame_WarmCache_RealDesign_OneScaleTick`
- warms the resolver once, nudges scale by 1%, times only the next call):
a single 1% scale change on the real aes_5x5 design cost 1187 ms, cv
2.44% - indistinguishable from `ColdCache_RealDesign`'s own 1245-1287 ms.
A "warm-cache zoom" was cold in every way that mattered.

The user's own original suggestion (drop `SkPicture` caching, render
directly to canvas, reuse the canvas across Placements) was considered
and rejected: the dominant cost isn't replaying a cached picture, it's
*regenerating the shape data* (viewport/layer filtering, pixel-space
transform, hairline decisions, tiny-instance discovery) that happens
whether or not the result also gets recorded into an `SkPicture`
afterward - removing `SkPicture` caching would only shave the marginal
recording cost, not the dominant regeneration cost, while losing the
reason it exists at all: it's what lets 1,000,000 placements of the same
Design share *one* recorded picture instead of regenerating shape data
1,000,000 times (`layout_stress_data.hpp`'s own ~14 ms `ColdCache_FullDepth`
number depends entirely on this).

**Fix**: `ensure_epoch` now tolerates scale drift up to
`kScaleDriftTolerance` (1.25, i.e. +/-25%) without rebuilding - two or
three consecutive real scroll-wheel ticks (10% each) stay within
tolerance before one real rebuild is needed, not one rebuild per tick.
`epoch_.scale` (and everything built from it while the epoch lives: node
construction, hairline/tiny-instance-collapse thresholds, baked-in local
pixel positions) stays frozen at whatever it was on the last real
rebuild; `render_layout_frame` applies a cheap final corrective canvas
scale (`scene.scale() / epoch_.scale`) around the whole composed picture,
so on-screen position/size still track the true live scale exactly
regardless of the drift - proven algebraically (position math is
`(dbu - live_pan) * epoch_scale`, pan was never frozen, only scale, so
multiplying the whole picture by `live_scale/epoch_scale` yields
`(dbu - live_pan) * live_scale`, exactly what a fresh build at the live
scale would have produced) and confirmed by a new pixel-level test,
`RenderLayoutFrameToleratesSmallScaleDriftStayingPixelAccurateAndReusingTheEpoch`.
Only the *simplification* decisions (hairline-vs-fill,
tiny-instance-dot-vs-recurse) lag slightly behind live scale during a
drift window, self-correcting the moment drift exceeds tolerance and a
real rebuild happens.

**Scoped deliberately to `render_layout_frame` only**, not the shared
`ensure_epoch` helper's other two callers (`resolve_design_picture`/
`build_layout_picture`, both used directly by tests/benchmarks with an
"exact caller-supplied scale" contract and no corrective wrapper of their
own) - an `allow_scale_drift` parameter (default `false`) gates it,
passed `true` only from `render_layout_frame`. Caught during review: the
first draft applied the tolerance unconditionally inside `ensure_epoch`
itself, which would have silently broken that contract for every other
caller (returning content baked at a stale scale with no way to know) -
none of the existing tests caught it since they all happen to use scale
deltas well outside the tolerance band.

Release build, `--benchmark_repetitions=5 --benchmark_report_aggregates_only=true`:

| Benchmark | Before | After | Δ |
| --- | --- | --- | --- |
| One real scale tick (1%), real aes_5x5 design, warm resolver | 1187-1245 ms (cv ~2%) | 570-572 ms (cv <1%) | **~2.2x faster** |

Diagnosed with `design_picture_recompute_count()` before landing the
fix: a zero-drift control (`scene.set_scale(scene.scale())`, forcing the
same code path with no actual scale change) showed the *same* ~570 ms
and the *same* `+1` recompute delta - proving the remaining 570 ms is
`build_top_layout_picture`'s own unconditional per-call work (it
increments `recompute_count_` once at its own top on every call,
regardless of whether any child node needed real recomputation), not
child-node re-resolution. The fix is working exactly as intended (child
nodes are fully reused, confirmed by the `+1` delta staying flat whether
or not scale actually drifted); the remaining ~570 ms - a separate,
pre-existing cost disproportionate to aes_5x5.def's own nearly-empty
top-level direct content (one DIEAREA, no ROW/TRACK/GCELLGRID, 25
placements, no labels drawn per-child) - is a real, distinct follow-up
worth its own investigation (likely `discover_layout_children`'s own
per-placement work or `run_pending()`'s own unconditional `wait_for_all()`
call), not something this change attempted to fix. Full 657-test suite
passes; `build_release` rebuilt clean.

### Follow-up (same day): the `wait_for_all()` cost was real - and separately fixed

Direct `std::chrono` bracketing (not the recompute-count proxy above)
found the actual answer: `run_pending()`'s own `wait_for_all()` call cost
**690 ms** on a warm resolver with a real design's larger graph, even
though `discover_layout_children` (0.7 ms), the resolved-instance loops
(~0 ms), and `record_local_picture` (14-16 ms) were all cheap - the
comment on `run_pending()` claiming "`wait_for_all()` on an already-
quiescent graph returns immediately, so this costs nothing extra on the
warm path" was **empirically false** at real-design scale (a real AES
macro places 41,344 real standard cells - `test_data/ISPD22__final_benchmarks/AES_1/design_original.def`'s
own `COMPONENTS 41344`; TBB's own per-call graph-traversal/
synchronization overhead apparently scales with the graph's node/edge
count, not with genuine pending work).

Reading `HierarchyLayoutNodeStage::wire_fan_in`'s own body confirmed the
one and only source of async work not already tracked by
`pending_leaf_triggers_`/`pending_layout_triggers_` (a manual
`fan_in_->try_put(...)` for an already-computed child, seeded when wiring
a **brand-new** node) is reachable *only* from `ensure_node_built`'s
"must create" branch - the same branch that's the *only* way anything is
ever added to `graph_->nodes`. So `graph_->nodes.size()` before vs. after
discovery (captured by the caller, no graph traversal needed) is a
precise, cheap proxy for "could `wire_fan_in` have seeded untracked async
work this call" - not a heuristic. `run_pending()` now skips
`wait_for_all()` when neither that *nor* an explicit pending-trigger
try_put happened this call - the two are the *only* sources of
outstanding work the original bug-fix comment (and a real, historically-
found use-after-free/data-race, ThreadSanitizer-found: a "Pure virtual
function called" abort at teardown, flaky recompute-count/null-picture
failures) was protecting against.

Verified the historically-buggy scenario is still safe: 30 consecutive
runs of the four tests most directly exercising `wire_fan_in`'s own
already-computed shortcut
(`ConcurrencySmokeTestManyDistinctReferenceDesignsResolveCorrectly`,
`IncrementalMultiRootDiscoverySharesAChildAcrossTwoRootsWithinOneEpoch`,
`PruningRemovesStaleDepthOnlyNodesButKeepsStillSharedNodesLiveAndUncomputed`,
`InterleavedRootsAlternatingEveryCallAreNeverPruned`) all passed clean.

**Confirmed with direct phase timing** (not the recompute-count proxy):
on the same warm-tick scenario, `run_pending()` dropped from 690 ms to
0.003-0.015 ms, and `build_top_layout_picture`'s own total dropped to
0.1-0.2 ms (was ~570 ms via the recompute-count proxy's own indirect
attribution) - the fix is real and complete for everything this
`HierarchyResolver` node-graph layer owns.

**But the overall `BM_..._OneScaleTick` benchmark number did not move**
(still ~570-573 ms) - because a *third*, separate cost dominates:
`render_layout_frame`'s own `rasterize_compose_.run(...)` call (actual
Skia rasterization of the composed picture into pixels) costs ~563 ms on
the identical warm tick, confirmed by the same direct phase timing.
This is genuine, largely unavoidable work - converting real, dense
routing/net geometry into actual pixels - not a caching bug; it already
uses `TiledRasterizePictureStage` (row-band-parallel rasterize, a prior
optimization pass - see this file's own 2026-08-30 entries). Consistent
with the original Tracy capture that started this whole investigation
(BUGS_AND_ENHANCEMENTS.md E13's own trace): `TiledRasterizePictureStage:
rasterize_tile` was already the single largest item in that capture,
47.2% of total time.

**Net result**: two real, independently-verified bugs fixed in the
`HierarchyResolver` node-graph layer (epoch-scale-drift, unconditional
`wait_for_all()`) - both now cost effectively nothing on a warm tick,
proven by direct measurement, not inference. The `BM_..._OneScaleTick`
number itself stays ~570 ms because rasterization - a fundamentally
different kind of cost (raster-level, not picture/node-cache-level) -
now dominates instead. Further improvement here would mean partial/
dirty-region raster caching (only re-rasterizing pixels that actually
changed), a materially larger, separate undertaking - flagged as a
follow-up, not attempted in this pass. Full 657-test suite passes
(including the 30x concurrency stress-repeat above); `build_release`
rebuilt clean.

## 2026-09-01 — text antialiasing: two real bugs fixed, but disabling it barely helps (E19)

The user reported the antialiasing toggle "doesn't work on all text -
some are hardcoded as true" and asked for a benchmark to see whether
fixing it would even be worth it performance-wise ("text render is
quite expensive... would be good to benchmark if this helps or not").

**Two real, independent bugs**, not one - both found the hard way, by
writing a real test first and watching it fail even after the first fix:

1. `draw_group`'s own `text_paint`/`label_origin_paint` (terminal/route
   label text and its own anchor-point cross marker) had `setAntiAlias(true)`
   hardcoded, unlike `fill`/`stroke` just above in the same function,
   which already correctly respected `antialiasing_enabled` - a real,
   accidental inconsistency, not a deliberate design boundary (contrary
   to what `Scene::antialiasing_enabled()`'s own doc comment claimed -
   corrected alongside this fix, along with `api.hpp`'s
   `le_is_antialiasing_enabled` and the matching TCL `register_command_help`
   text, all three previously saying "text paints... always antialiased").
2. **Even after fixing (1), glyph edges didn't change** - confirmed by
   writing `DrawGroupAntiAliasing.DisablingAntiAliasingAlsoProducesHardEdgesForText`
   first and watching it fail (260 fractional-alpha pixels present with
   `antialiasing_enabled=false`, expected 0). Root cause: Skia's modern
   API controls glyph antialiasing via `SkFont::setEdging()`, not
   `SkPaint::setAntiAlias()` at all - the paint's own AA flag still
   matters for everything else about a text paint (color, etc.), but is
   a complete no-op for the actual glyph rasterization `canvas.drawString()`
   does. Every `SkFont` construction in `draw_helpers.hpp` used the
   default edging (`kAntiAlias`) regardless of the paint - including
   `draw_placement_labels`' own text (E13), which *looked* already
   correct (it did thread `antialiasing_enabled` into its own
   `text_paint`) but was silently still always-antialiased at the glyph
   level, exactly matching the user's own "some are hardcoded as true"
   report. Fixed both `draw_group` and `draw_placement_labels` with an
   explicit `font.setEdging(antialiasing_enabled ? kAntiAlias : kAlias)`.
   `draw_ruler_label`'s own text (fixed, small-count interactive chrome -
   one label per user-drawn ruler segment) is deliberately left
   always-antialiased, matching the corrected doc comments' own
   "low-volume chrome stays AA'd" distinction.

**The benchmark** (the user's own second ask): `BM_DrawGroup_TextLabels_AntialiasingOn`/
`_Off` - 20,000 short terminal-style labels (a realistic dense-design pin
count) through `draw_group` directly, antialiasing on vs. off, kept as a
permanent pair (a live runtime toggle, not a one-time change worth only
a git-stash A/B):

| Benchmark | Result |
| --- | --- |
| `BM_DrawGroup_TextLabels_AntialiasingOn` (20,000 labels) | 28.1 ms (cv 1.16%) |
| `BM_DrawGroup_TextLabels_AntialiasingOff` | 27.5 ms (cv 0.44%) |

**~2% difference - noise, not a meaningful win.** This actually confirms
what a much older comment on this same code already guessed ("text
labels are a small minority of draw calls relative to shapes/rects/paths...
a non-issue") - text-drawing cost here is dominated by per-label
`SkFont`/glyph-shaping overhead, not by the AA-vs-non-AA rasterization
step itself, unlike real fill/stroke geometry (where disabling AA *does*
measurably help at scale - see this file's own hairline-simplification
entries). So: the bug was real and worth fixing for correctness (a user
who disables AA should see it applied consistently, not silently
excluded from some text), but not for the performance reason originally
suspected. Full 658-test suite passes; both `build`/`build_release`
rebuilt clean.

## 2026-09-02 — SkRTreeFactory bounding-box hierarchy for the design picture (E25)

The user asked whether recording with an `SkRTreeFactory`-backed BBH
would help raster performance. The natural place this could pay off is
`TiledRasterizePictureStage` (2026-08-30 entry above) - it tile-splits
the viewport into row bands and calls `drawPicture()` against the SAME
whole picture once per tile/clip; without a BBH, `SkPicture::playback`
has to walk and clip-test every recorded op for every single tile, even
ops nowhere near that tile's own row band.

Two new isolated benchmark pairs against the 1,000,000-shape stress
fixture, recording the same real content (`draw_grid` + `draw_shape_groups`,
matching `BuildDesignPictureStage::compute` exactly) into a plain picture
vs. an RTree-backed one, then (a) timing `TiledRasterizePictureStage`'s
own real tile-loop against each, and (b) timing the recording itself:

| Benchmark | Result |
| --- | --- |
| `BM_TiledRasterizePlayback_NoBBH` | 14.7 ms (11.6 ms CPU) |
| `BM_TiledRasterizePlayback_WithRTree` | 5.48 ms (2.89 ms CPU) |
| `BM_RecordPicture_NoBBH` | 2132 ms |
| `BM_RecordPicture_WithRTree` | 2183 ms |

**~2.7x faster tiled playback (wall time), ~4x less CPU work**, for
~2% extra one-time recording cost (well within this benchmark's own
run-to-run stddev, ~5%) - a clear, decisive win, since playback happens
on every pan/zoom/rasterize tick while recording only happens when
real content actually changes. Applied: `BuildDesignPictureStage`
(Abstract-view) and `BuildLayoutPictureStage` (Layout-view, every node -
see its own doc comment for why a nested node's picture benefits too,
not just the top-level one handed to `RasterizeComposePipeline`) both
now record with `SkRTreeFactory`. Left alone: `BuildTinyDotsPictureStage`
and the selection/ruler/mouse-overlay pictures - none of those go
through `TiledRasterizePictureStage`'s own tiled path; each is played
back via a plain `RasterizePictureStage` exactly once per frame with no
clip narrower than the whole viewport, so there's no repeated-clipped-
query pattern for a BBH to accelerate. Full 666-test suite passes; both
`build`/`build_release` rebuilt clean.

## 2026-09-24 — shape_* operations: partitioned merge + sweep fracture; free-shape rendering cost

First benchmarks for the `shape_*` TCL commands (NEW_FEATURES_SEPT_2026.md
item 1) and for rendering the free-standing shapes they create
(`src/pipelines/benchmarks/shape_ops_benchmark.cpp`, in `pipeline_benchmarks`).
Machine: AMD Ryzen 9 7950X, WSL2 Linux, GCC, `build_release`
(`-DENABLE_COVERAGE=OFF`). Single runs (`--benchmark_min_time=0.1s`) for the
geometry table; render table is the mean of 3 repetitions (stddev ≤ 5 ms).

**Geometry fixture:** a synthetic "clustered" layer - N rects as N/4 disjoint
clusters of 4 overlapping rects, so a merge leaves N/4 separate polygons (a
real layer's usual shape: many disjoint pieces - a single merged polygon is
cheap to fold into however it's done). Boolean ops use two such layers, the
second shifted by (6,6); the `_Holes` case is one plate with N/4 holes.

The first run exposed two superlinear hot spots: 10x more rects cost ~70x
more time, and 100k didn't finish inside 15 minutes.

1. **Merging**: Boost's overlay is superlinear in how many polygons each
   operand holds (a single union of two 2,500-polygon sets alone took
   ~1.45 s). Fix: `bbox_components` (bulk-loaded R-tree + union-find)
   groups parts whose bboxes overlap or touch; the balanced union runs only
   within each component and the results are concatenated. Boolean ops do
   the same across both groups' polygons, skipping the overlay entirely for
   a component that holds only one side.
2. **Fracturing a holed region** (TO RECTS, a boolean result with holes, and
   SHRINK via its complement) intersected every strip with the whole polygon
   - (strips x vertices). Fix: an exact sweep over the vertical edges
   (active set in x order, even-odd pairing, two-pointer strip merge) for
   rectilinear geometry; the old per-strip intersection stays as the
   fallback for non-rectilinear input. SHRINK also now erodes each merged
   polygon against its own small complement instead of one plate with a
   hole per polygon.

| Benchmark | N | Before | After |
| --- | --- | --- | --- |
| `BM_ShapeBoolean/Or` | 1k / 10k / 100k | 27.1 / 1,949 ms / >15 min | 9.4 / 102 / 1,003 ms |
| `BM_ShapeBoolean/And` | 1k / 10k / 100k | 25.8 / 1,938 ms / — | 9.4 / 95 / 971 ms |
| `BM_ShapeBoolean/Not` | 1k / 10k / 100k | 31.9 / 4,113 ms / — | 9.6 / 98 / 1,005 ms |
| `BM_Merge_LeftFold` (`Geometry::union_shapes`) | 1k / 10k | 383 / 44,064 ms | (unchanged, not used by shape_*) |
| `BM_Merge_Balanced` | 1k / 10k / 100k | 7.5 / 242 ms / — | 3.9 / 38 / 393 ms |
| `BM_ShapeToRects` | 1k / 10k / 100k | 17.8 / 344 ms / — | 3.9 / 39 / 399 ms |
| `BM_ShapeToRects_Holes` | 250 / 2,500 holes | 155 / 5,360 ms | 21 / 291 ms |
| `BM_ShapeSize/Grow` | 1k / 10k / 100k | 33.8 / 719 ms / — | 7.2 / 70 / 726 ms |
| `BM_ShapeSize/Shrink` | 1k / 10k / 100k | 164 / 5,828 ms / — | 22 / 219 / 2,202 ms |
| `BM_ShapeOutlinePaths` | 1k / 10k / 100k | 7.4 / 245 ms / — | 3.8 / 38 / 391 ms |

**Every operation now scales linearly from 1k to 100k**, 10-42x faster at 10k.
The balanced merge (chosen earlier without a benchmark) is confirmed: the
left fold is 51x slower at 1k and 182x at 10k (quadratic - 44 s for 10k
rects). `Geometry::union_shapes` still uses the left fold; nothing on a hot
path calls it with more than a handful of parts today, so it's left alone.

**Rendering free shapes** (AES 1x1, depth 1; free rects spread over the
design on the first 4 routing layers - `Layout` = the top Layout's own free
shapes, `Cell` = the most-placed cell's Abstract, 18,307 placements):

| Benchmark | Free shapes (drawn instances) | Mean |
| --- | --- | --- |
| `BM_HierarchyResolver_FreeShapes/Layout` (cold collect) | 0 / 10k / 100k | 218 / 222 / 244 ms |
| `BM_HierarchyResolver_FreeShapes/Cell` | 0 / 10 (183k) / 100 (1.83M) | 215 / 219 / 216 ms |
| `BM_WarmTier_FreeShapes/Layout` (pan frame) | 0 / 10k / 100k | 80.1 / 80.1 / 81.2 ms |
| `BM_WarmTier_FreeShapes/Cell` | 0 / 10 / 100 | 81.0 / 74.9 / 80.9 ms |

**Free shapes cost ~0.26 us each to collect and nothing measurable per warm
frame** (viewport culling; a cell's content is rasterized once per distinct
cell, so 100 free shapes drawn in 18,307 placements cost the same as none).
Both benchmarks carry untimed proof counters so a flat result can't be
vacuous: `custom_shapes_collected` equals the free-shape count exactly, and
every non-zero run's `frame_checksum` differs from the zero-shape frame's.

## 2026-09-25 — flightlines: net endpoint index vs. per-selection lines

`src/pipelines/benchmarks/flightline_benchmark.cpp` - synthetic linked
netlist, one 4-pin cell placed P times, every pin on a net of 2-10 pins
(shuffled across the design). Release build, WSL2 Linux, GCC.

| Benchmark | Time |
|---|---|
| `BM_Flightline_BuildIndex/10000` | 3.8 ms |
| `BM_Flightline_BuildIndex/100000` | 116 ms |
| `BM_Flightline_Lines/100000/1` (1 selected, 19 lines) | 0.002 ms |
| `BM_Flightline_Lines/100000/100` (2.4k lines) | 0.54 ms |
| `BM_Flightline_Lines/100000/10000` (233k lines) | 107 ms |

Why api.cpp's flightline cache has two levels: the whole-Layout
`NetEndpointIndex` (Pin.net/PhysicalPort.net have no reverse index in
Root) costs ~1.2 us per placement, so it's rebuilt only on a Root mutation;
a selection change reuses it and pays only for the selected placements'
own lines - 2 us for a typical single-cell click on a 100k design, instead
of 116 ms if the index were rebuilt per click. Nothing is computed at all
while the FLIGHTLINE purpose is hidden (its default).

## 2026-09-27 — Layout-view click selection from the render tree

`src/pipelines/benchmarks/selection_profile.cpp` (target `selection_profile`, Release):
- **Setup:** loads a real `test_data/aes_scaling_<label>.def` through the C API, opens its Layout (hierarchy depth 1) in a 1280x800 viewport and renders it once, as the GUI does before anyone can click.
- **Measurement:** times Select-mode clicks (`le_mouse_down`/`le_mouse_up`) at the view center, zoom-fit and 20x zoomed in, and reports the first click separately.

WSL2 Linux, GCC.

**Before, every click scanned the whole design,** growing linearly with its size: 28 ms at 1x1, 369 ms at 3x3, about 2.7 s at 8x8. Measured with temporary timers at 3x3:
- vias: 160 ms, every route shape's via boxes;
- route/port shapes: 195 ms, every shape id bucketed by layer, then tested;
- placements: 16 ms, every placement's world bbox re-resolved.

**Now clicks read the render tree.**
- **Chunk sources:** `HierarchyResolverStage`'s selectable chunks (route tiles, PORTS, placement tiles) carry `ChunkSources`, index-parallel to their render shapes: the ShapeId behind each (a via's owning Shape), and the PlacementId behind each batched placement rect.
- **Candidates:** a click or rubber band (api.cpp's `layout_candidates`) queries the top node's per-chunk rtrees in the last resolver output (`ViewRenderPipeline::resolved_output()`), adds everything the change log says was edited since that output, and exact-tests only those candidates with the existing hit-test code.
- **Fallback:** with no matching render (another layout or depth), or with edits since it that could move objects unlogged (boundaries, via definitions, designs), it scans the whole Layout as before.

| | 1x1 | 3x3 | 5x5 | 8x8 |
|---|---|---|---|---|
| click, before (every click) | 28 ms | 369 ms | - | ~2.7 s (linear) |
| **first click** | **1.0 ms** | **25 ms** | **28 ms** | **1.5 ms** |
| later clicks | 0.5 ms | 25 ms | 25 ms | 0.5-0.7 ms |
| memory added by the click | 0 | 0 | 0 | 0 |

**Cost is paid in the resolver instead:**
- **Memory:** +234 MB resident after the cold resolve at 8x8 (14.12 GB vs 13.89 GB, 1.7%).
- **Time:** +2.7% cold resolve (10.19 s vs 9.93 s, same build with source recording disabled, median of 3). Incremental edits are unchanged (placement move 6 ms, route edit 20 ms at 8x8).

A first version grew thousands of small per-layer source vectors push by push, and cost 28% of the cold resolve at 8x8 (12.7 s): memory churn that barely showed at 1x1 (+5%). Recording each tile's sources into one flat list, then distributing them into exactly-reserved per-layer lists once the tile is complete, brought that down to 2.7%. Caching the per-layer map lookup alone changed nothing.

The 25 ms at 3x3/5x5 is their center point, which sits on dense special-net routing: about 60 objects under the point, hundreds of candidates. Two exact-test costs there were fixed along the way (`Geometry::find_hit_pieces`), both verified exact against the old buffering:
- **Zero-width paths:** these buffer to nothing and so are never hit. Real designs have 3432-point zero-width special-net paths that were being buffered on every click; they now return "no hit" at once (`point_in_orthogonal_path`).
- **Open orthogonal paths** are tested directly as a union of segment rectangles, with edges truncated as `path_to_polygons` truncates them. Randomized equality tests cover edge points and negative coordinates.
- **Other paths** are buffered only if the point lies within a segment's bbox grown by the miter's reach (`path_may_contain`); a randomized test shows the pre-filter never drops a hit.

Those fixes took the dense-point click from 48 ms to 24 ms. `ViaHitBoxes` also stopped building a `std::string` key for every via instance.

A separate grid index (`LayoutSelectionIndex`, built on the first click and caught up from the change log) was tried first. It made later clicks just as fast but cost 1.8 s on the first click at 8x8, plus about 450 MB. It was replaced by this approach, which reuses the tree the render already built.

## 2026-10-03 — Compose: overlay-only changes reuse the composited hierarchy

`BM_ComposeCursorMove` (`compose_benchmark.cpp`) composes the same
`RasterizeOutput` repeatedly, changing only the cursor position and
`mouse_version`, as a mouse move over an unchanged view does. Release
build, WSL2 Linux, GCC, mean of 5.

| Benchmark | Before | After |
|---|---|---|
| `BM_ComposeCursorMove/1x1` | 6.55 ms | 0.435 ms |
| `BM_ComposeCursorMove/3x3` | 8.77 ms | 0.441 ms |
| `BM_Compose/1x1` (pan) | 6.45 ms | 5.96 ms |
| `BM_Compose/3x3` (pan) | 8.41 ms | 7.55 ms |

Every overlay (cursor box, selection, ruler, drag rectangle, ...) is drawn
in `ComposeStage`, so a mouse move used to re-composite every visible
child image. On the caravel full chip (`tcl/caravel.tcl`, zoom-fit, depth
2, 1600x1000) that was 30 ms per mouse move, long enough to show the
GUI's rendering indicator. `ComposeStage` now keeps the pre-overlay image
keyed on its input, `top_level` and `scale`, and an overlay-only change
copies it and redraws just the overlays: 0.78 ms per mouse move on
caravel. The cost is one extra frame-sized image held by the stage.

## 2026-10-03 — Viewport cull: nested images sized to their visible region

Rasterize used to size every nested node's image to the node's whole
extent, capped at 8192 px a side. Zoomed into a block larger than that
(caravel_core is 4767 um tall, so from about 1.7 px/um), everything
beyond 8192 px from the block's lower-left corner was cut off and its
contents vanished. `ViewportCullStage` now carries each node's visible
region in its own local space - the union of what every surviving
instance shows - and culls a node's children against it; Rasterize sizes
nested images to that region. Release build, WSL2 Linux, GCC, mean of 5.

| Benchmark | Before | After |
|---|---|---|
| `BM_ViewportCull/1x1` | 0.114 ms | 0.122 ms |
| `BM_ViewportCull/3x3` | 0.454 ms | 0.364 ms |
| `BM_ViewportCull/5x5` | 0.976 ms | 0.866 ms |
| `BM_WarmTier/1x1` | 50.7 ms | 40.3 ms |
| `BM_WarmTier/3x3` | 229 ms | 194 ms |
| `BM_WarmTier/5x5` | 183 ms | 141 ms |

The cull does one inverse transform and rect union per surviving
placement instead of a transform compose, at about the same cost. The
warm tier gets faster because partly visible nested nodes now rasterize
only their visible part.

## 2026-10-05 — One polymorphic `Shape.owner` instead of nine owner ids (#65)

Shape's nine typed owner ids (8 bytes each, exactly one set) became one
12-byte `ShapeOwner`. Release builds, same configuration (Tracy on), WSL2.

**Memory** — `native_format_profile 8x8 3` (2.87M Shapes, 1476 MB DEF):

| | before | after |
|---|---|---|
| Shape slot | 424 B | 360 B |
| Shape pool after the DEF read | 1778 MB | 1510 MB |
| RSS after the DEF read | 4762 MB | 4579 MB (-3.8%) |
| `.led` load | 3961 ms | 4229 ms (single run) |

`resolver_profile 4x4 5`: RSS after load 1166 -> 1114 MB (-4.5%), peak
3769 -> 3702 MB.

**Time** — `resolver_profile 4x4 5`, seven runs each, alternating a `main`
build and this one. Every phase is bimodal on this machine, in both builds:
a run is either "fast" or "slow" across the board, so medians mostly measure
which mode a run hit. Compared mode for mode:

| resolve (ms) | main fast | owner fast | main slow | owner slow |
|---|---|---|---|---|
| total | 2131-2185 | 2170-2182 | 2402-2489 | 2390-2408 |
| routes phase | 1247-1280 | 1304-1306 | 1416-1462 | 1409-1429 |
| placements phase | 83-87 | 83-84 | 154 | 151-156 |

The routes phase is about 3% slower in the fast mode (the owner accessor's
extra comparison per Shape read); nothing else moved. Cull and rasterize
were within noise (fit rasterize warm 581 -> 576 ms).

## 2026-10-06 — Compose: extension overlay passes (#76)

`ComposeStage` now runs `ViewRenderOptions::extension_overlays` after its own
overlays, each between a `save()`/`restore()`, and redraws on a new
`extension_overlay_version`. With no extension overlays (this build has
none registered in the benchmark), the added work is one empty-vector check
per compose. Release, `pipeline_benchmarks`, 5 repetitions, medians (ms):

| | before | after | after (rerun) |
|---|---|---|---|
| BM_Compose/2x2 | 6.84 | 6.98 | 6.92 |
| BM_Compose/3x3 | 7.73 | 7.82 | 7.82 |
| BM_ComposeCursorMove/2x2 | 0.462 | 0.483 | 0.470 |
| BM_ComposeCursorMove/3x3 | 0.466 | 0.468 | 0.489 |

Within run-to-run noise (about ±3% here: the same build's two runs differ
as much as before/after). An extension overlay itself costs whatever it
draws, on every cursor move; the SDK asks overlays to stay quick.

## 2026-10-07 — Renderable classes: resolver chunks per render= class (#77)

`HierarchyResolverStage` gains one fixed chunk per renderable class
(`renderable_classes.hpp`) after its four core chunks, `collect_dirty` maps
their changes, and the Layout hit tests visit their shapes. A build without
extensions has no renderable classes, so every added loop is over an empty
list. Release, same machine; `pipeline_benchmarks` 5 repetitions (medians, ms)
and one `resolver_profile 4x4 5` each:

| | before | after |
|---|---|---|
| BM_HierarchyResolver/2x2 | 560 (sd 108) | 548 (sd 104) |
| BM_HierarchyResolver/3x3 | 1452 (sd 202) | 1341 (sd 215) |
| BM_ViewportCull/2x2 | 0.216 | 0.215 |
| BM_ViewportCull/3x3 | 0.318 | 0.321 |
| resolve_total_ms (4x4) | 2327 | 2218 |
| resolve.layout.routes_ms | 1355 | 1256 |
| edit.route_shape.resolve_ms | 10.13 | 10.09 |
| edit.placement_move.resolve_ms | 1.58 | 1.58 |
| rss_peak_mb | 3703 | 3746 |

Within noise: the resolver's timings are bimodal on this machine (2026-10-05
entry), and the stddevs are larger than the differences. With a renderable
class, its chunk costs what its objects' shapes cost, like the PORTS chunk.

## 2026-10-07 — Tiled renderable classes (#78)

A renderable class with `tiled=True` gets spatial tiles after the placement
tiles instead of a fixed chunk; `collect_dirty` records touched objects for
`retile`. Without extensions every added loop is over an empty list. Release,
same machine; "before" is the previous entry's "after":

| | before | after |
|---|---|---|
| BM_HierarchyResolver/2x2 | 548 (sd 104) | 539 (sd 107) |
| BM_HierarchyResolver/3x3 | 1341 (sd 215) | 1264 (sd 213) |
| resolve_total_ms (4x4) | 2218 | 2111 |
| resolve.layout.routes_ms | 1256 | 1238 |
| edit.route_shape.resolve_ms | 10.09 | 9.87 |
| edit.placement_move.resolve_ms | 1.58 | 1.60 |
| rss_peak_mb | 3746 | 3802 |

Within noise. hello_ext's `TiledPinsDrawSelectAndMoveBetweenTiles` (6001
pins, four tiles) checks that a move between tiles updates incrementally.

## 2026-10-09 — Compact list fields for Shape (#94)

`ShapeData`'s twelve lists (and `RenderShape`'s four) are `CompactVector`s,
one pointer each, instead of `std::vector`s (24 bytes each, even empty). On
`aes_scaling_8x8` only `paths` (2.85M of 2.87M Shapes) and `vias` (2.45M)
are commonly non-empty; `polygons` and `polygon_masks` ~1000 each, the rest
none. Release, WSL2, medians of 3 (`native_format_profile 8x8 1` and
`pipeline_stage_benchmark` ColdStartZoomFit, depth 0, 1000x1000):

| | before | after |
|---|---|---|
| Shape slot bytes | 360 | 168 |
| Shape pool slot storage (MB) | 1510 | 705 |
| LEF+DEF read (ms) | 47535 | 45242 |
| RSS after the read (MB) | 4580 | 4470 |
| .led save, zstd 1 (ms) | 4738 | 4511 |
| .led load (ms) | 3714 | 3464 |
| .led size (MB) | 228.6 | 228.6 |
| HierarchyResolver (ms) | 11537 | 9884 |
| HierarchyResolver output (bytes) | 4.76 G | 2.80 G |
| RSS after the resolver (MB) | 12884 | 10543 |
| Rasterize (ms) | 1959 | 1680 |

The read's RSS falls less than the pool (110 vs 805 MB): the pool's old
blocks from growing by doubling stay with mimalloc after the read (see #93's
comment). The resolver's cache is where the saving shows.

## 2026-10-09 — Per-layer renderable classes (#120)

`Render(per_layer=True)` adds a column for the class's purpose to every
physical layer's row; hello_ext's `HelloPin` uses it. `build_release` has no
extensions (the change is inert there), so both sides were built as Release
trees with `LE_EXTENSION_DIRS=hello_ext`: before, `HelloPin` on its own row
only; after, also a column on each layer. `aes_scaling_*` has no pins, so
this measures the cost of the extra view layers alone. `pipeline_benchmarks`,
means of 5 (cv in brackets), Ryzen 9 7950X, WSL2:

| | before | after |
|---|---|---|
| BM_LayerGeneration (every size) | 106 us (≤1.1%) | 112-113 us (≤2.8%) |
| BM_HierarchyResolver/1x1 | 127 ms (1.1%) | 131 ms (1.2%) |
| BM_HierarchyResolver/2x1 | 261 ms (6.2%) | 263 ms (1.5%) |
| BM_HierarchyResolver/2x2 | 524 ms (6.8%) | 542 ms (5.2%) |
| BM_HierarchyResolver/3x2 | 825 ms (8.0%) | 829 ms (5.1%) |
| BM_HierarchyResolver/3x3 | 1259 ms (7.1%) | 1248 ms (4.8%) |

Building the layer set costs ~7 us more (one more view layer per physical
layer), once per Technology change. The resolver is within noise from 2x1 up;
1x1's +3% is outside its 1.1% cv, most likely `ViewLayerSet::find`'s linear
scan of a longer lookup list, which every route shape does.

## 2026-10-09 — Labels for renderable classes (#121)

`Render(label_field=...)`: hello_ext's `HelloMarker` is labelled with its
name. As for #120, both sides were scratch Release trees with
`LE_EXTENSION_DIRS=hello_ext` (`build_release` has no extensions);
`aes_scaling_*` has no renderable objects, and an unlabelled class compiles to
the old code (`if constexpr` on `R::has_label`). `pipeline_benchmarks`, means
of 5 (cv in brackets), Ryzen 9 7950X, WSL2:

| | before | after |
|---|---|---|
| BM_HierarchyResolver/1x1 | 130 ms (1.7%) | 130 ms (1.3%) |
| BM_HierarchyResolver/2x1 | 264 ms (3.4%) | 261 ms (1.4%) |
| BM_HierarchyResolver/2x2 | 553 ms (14.1%) | 554 ms (13.3%) |
| BM_HierarchyResolver/3x2 | 840 ms (14.9%) | 837 ms (13.3%) |
| BM_HierarchyResolver/3x3 | 1286 ms (11.3%) | 1337 ms (10.8%) |
| BM_RasterizeBlend2D/1x1 | 36.9 ms (0.7%) | 37.1 ms (0.9%) |
| BM_RasterizeBlend2D/2x2 | 202 ms (0.6%) | 202 ms (0.5%) |
| BM_RasterizeBlend2D/3x3 | 249 ms (0.6%) | 252 ms (0.5%) |

Within noise; Rasterize's code is unchanged (labels use its existing text
pass).

## 2026-10-10 — Constant-time ViewLayerSet::find (#173)

`find(LayerId, purpose)` was a linear scan over every view layer, called
once per route shape by the resolver; it is now a dense table indexed by
`(layer.index, purpose)`. Measured without extensions (`build_release`) and
with hello_ext (a scratch Release tree, `LE_EXTENSION_DIRS=hello_ext`, so
`HelloPin` adds a per-layer column). `pipeline_benchmarks`, means of 5 (cv in
brackets), Ryzen 9 7950X, WSL2:

| | no ext, before | no ext, after | hello_ext, before | hello_ext, after |
|---|---|---|---|---|
| BM_HierarchyResolver/1x1 | 129 ms (3.1%) | 120 ms (2.4%) | 135 ms (2.4%) | 121 ms (1.8%) |
| BM_HierarchyResolver/2x1 | 253 ms (2.9%) | 239 ms (3.6%) | 270 ms (1.9%) | 253 ms (3.2%) |
| BM_HierarchyResolver/2x2 | 521 ms (6.6%) | 511 ms (15.8%) | 549 ms (7.2%) | 526 ms (7.8%) |
| BM_HierarchyResolver/3x2 | 795 ms (5.8%) | 736 ms (4.3%) | 857 ms (10.1%) | 762 ms (5.0%) |
| BM_HierarchyResolver/3x3 | 1275 ms (8.8%) | 1162 ms (7.3%) | 1220 ms (3.9%) | 1129 ms (3.8%) |
| BM_HierarchyResolver/5x5 | 3499 ms (6.9%) | 3277 ms (6.9%) | 3660 ms (8.3%) | 3316 ms (6.0%) |

`BM_LayerGeneration` is unchanged (104-112 us in every column).
`pipeline_stage_benchmark` ColdStartZoomFit, median of 3, ms, resolver /
all stages:

| | no ext, before | no ext, after | hello_ext, before | hello_ext, after |
|---|---|---|---|---|
| 1x1 | 120 / 166 | 103 / 146 | 111 / 153 | 103 / 145 |
| 2x1 | 237 / 313 | 214 / 289 | 238 / 315 | 217 / 294 |
| 2x2 | 478 / 623 | 444 / 590 | 473 / 621 | 442 / 590 |
| 3x2 | 889 / 1146 | 826 / 1058 | 868 / 1110 | 792 / 1027 |
| 3x3 | 1420 / 1767 | 1295 / 1640 | 1426 / 1772 | 1382 / 1721 |

The resolver is 6-11% faster at most sizes (2x2, the noisiest, 2-4%). A per-layer renderable class no longer costs
anything here: `BM_HierarchyResolver/1x1` with hello_ext matches the run
without it (121 vs 120 ms, where #120 measured +3%).

## 2026-10-10 — Compact Wires for routed wiring (#165)

A Route's wiring on each layer is one `Wire` (16-byte int32 segments, 28-byte
vias referencing their Via/LayoutVia) instead of a route Shape with heap
`Path`s and named `ShapeVia`s; what a Wire can't hold stays in a route Shape.
Measured first (`native_format_profile`'s new `route_*` metrics, 8x8): 16.5M
paths, 91% Manhattan two-point and 99.9% at the layer's default width, 1.71 GB
of heap (~103 B each); 11.7M vias, 1.27 GB (~109 B each).

`native_format_profile 8x8 1`, Release, WSL2, one run each:

| | before | after |
|---|---|---|
| RSS after the LEF+DEF read (MB) | 4470 | 2658 |
| Shape pool: objects / slot storage (MB) | 2.87M / 705 | 1.42M / 352 |
| Wire pool: objects / slot storage (MB) | - | 2.87M / 201 (48 B slots) |
| Route geometry heap (MB) | 2979 | 1192 (Wires 664, Shapes 528) |
| LEF+DEF read (ms) | 44902 | 47597 |
| .led save, zstd 1 (ms) | 4845 | 4638 |
| .led load (ms) | 3485 | 2230 |
| RSS after the load (MB) | 9046 | 5914 |
| .led size (MB) | 228.6 | 233.2 |

The 1.42M Shapes left are the fixture's power grid: the 2x2+ DEFs (written by
an older DEFWriter) chain a special net's vias into one path, which reads as
long diagonal paths, and its 2.46M vias name `Via6Array-0_n`, which no VIA or
VIARULE defines (they render nothing, before and after).

`pipeline_benchmarks`, means of 5 (cv in brackets), main vs this branch,
Ryzen 9 7950X, WSL2:

| | before | after | peak RSS before / after (MB) |
|---|---|---|---|
| BM_HierarchyResolver/1x1 | 121 ms (3.4%) | 112 ms (2.5%) | 246 / 223 |
| BM_HierarchyResolver/2x1 | 248 ms (3.3%) | 243 ms (1.2%) | 513 / 415 |
| BM_HierarchyResolver/2x2 | 536 ms (15.5%) | 509 ms (12.5%) | 1022 / 825 |
| BM_HierarchyResolver/3x2 | 756 ms (13.8%) | 814 ms (16.0%) | 1666 / 1314 |
| BM_HierarchyResolver/3x3 | 1183 ms (12.6%) | 1193 ms (14.2%) | 2614 / 2023 |
| BM_HierarchyResolver/5x5 | 3292 ms (6.6%) | 3489 ms (10.9%) | 5994 / 4872 |
| BM_RasterizeBlend2D/1x1 | 39.9 ms (1.1%) | 38.8 ms (1.9%) | |
| BM_RasterizeBlend2D/2x2 | 207 ms (0.7%) | 205 ms (0.4%) | |
| BM_RasterizeBlend2D/3x3 | 234 ms (1.1%) | 236 ms (3.8%) | |
| BM_RasterizeBlend2D/5x5 | 205 ms (1.8%) | 205 ms (1.2%) | |

Resolve time is within noise (the resolver still builds a heap `Path` per
wire run for its cache, as before); peak RSS falls 9-23%. Rasterize is
unchanged. Reading a Wire directly in the render cache, instead of copying it
into `Path`s, is the next step for the resolver's memory.

## 2026-10-30 — Linear cascade deletes (#239)

`delete_benchmark` (`src/api/benchmarks/delete_benchmark.cpp`, new): one
Layout with N Routes (and N Placements), deleted through the generated
edit ops inside one recording transaction. Release, WSL2 Linux, GCC,
`--benchmark_repetitions=5 --benchmark_report_aggregates_only=true`, means.

| Benchmark | N | Before | After |
|---|---|---|---|
| BM_DeleteLayoutCascade | 10k | 15.0 ms | 3.22 ms |
| BM_DeleteLayoutCascade | 40k | 210 ms | 16.6 ms |
| BM_DeleteEveryRoute (oldest first) | 10k | 7.43 ms | 7.29 ms |
| BM_DeleteEveryRoute (oldest first) | 40k | 107 ms | 105 ms |
| BM_DeleteEveryOtherRoute | 10k | 9.04 ms | 8.97 ms |
| BM_DeleteEveryOtherRoute | 40k | 139 ms | 137 ms |

A cascade now deletes each level newest first, and a child-list removal
checks the last element before scanning, so each child comes off the end
of its parent's list: 4× the objects now costs 5× the time, not 14×.
Single deletes in list order still cost O(list) each: the vector erase
shifts what's after the child. A first try that scanned only from the
back made oldest-first deletes 3.5× slower (375 ms at 40k), hence
"last element, then from the front".

## 2026-11-01 — Batch deletes (#239)

`delete_benchmark` gains `delete_route_batch` cases (what `delete_route
$list` and the GUI's selection delete now run): one pass per child list
the batch leaves instead of one shift per object. Same setup as above.

| Benchmark | N | Mean |
|---|---|---|
| BM_DeleteEveryRoute (one at a time) | 40k | 106 ms |
| BM_DeleteEveryRouteBatch | 10k | 2.18 ms |
| BM_DeleteEveryRouteBatch | 40k | 10.6 ms |
| BM_DeleteEveryOtherRoute (one at a time) | 40k | 137 ms |
| BM_DeleteEveryOtherRouteBatch | 10k | 1.24 ms |
| BM_DeleteEveryOtherRouteBatch | 40k | 6.20 ms |
| BM_UndoDeleteEveryOtherRouteBatch | 10k | 0.786 ms |
| BM_UndoDeleteEveryOtherRouteBatch | 40k | 3.58 ms |

4× the objects costs 5× the time (hash-set lookups leave cache), against
14-15× one at a time. Undo restores each list with one merge.
Single deletes and the cascade are unchanged (106 ms, 16.4 ms at 40k).

## 2026-11-12 — Flow graph vs direct stage calls (#256)

`pipeline_graph_benchmark.cpp` runs `ViewRenderPipeline`'s five stages
through a `flow::graph` (try_put/wait_for_all, as `run()` does) and as
direct `execute()` calls. A no-op tick forces every stage through on a
cache hit, so it measures the hand-off alone; a pan tick is
`BM_WarmTier`'s (Cull, Rasterize, Compose recompute). Release, GCC,
32-thread WSL2 host, 5 repetitions.

| Benchmark | Graph | Direct |
|---|---|---|
| BM_PipelineNoOpTick/1x1 | 6.38 us | 1.23 us |
| BM_PipelineNoOpTick/3x3 | 6.31 us | 1.25 us |
| BM_PipelinePanTick/1x1 | 39.2 ms (cv 4.7%) | 40.1 ms (cv 4.0%) |
| BM_PipelinePanTick/3x3 | 196 ms (cv 5.5%) | 200 ms (cv 8.6%) |

The graph costs ~5 us per frame regardless of design size, far below
pan-frame noise. The single graph stays.

## 2026-12-08 — Rollback traces on Tcl commands (#383)

Every registered core and extension Tcl command runs under an execution
trace that takes a savepoint as it starts and rolls back on an error.
`scripts/rollback_trace_benchmark.tcl` (Release `le_tcl`, Tcl 8.6.14),
best of 5 runs, per call. Machine: AMD Ryzen 9 7950X, WSL2.

| Command                 | Traced    | Traced, in a step | Untraced  |
| ----------------------- | --------- | ----------------- | --------- |
| `get_libraries`         | 5.74 us   | 5.65 us           | 2.28 us   |
| `get_properties .name`  | 6.86 us   | 6.75 us           | 3.20 us   |
| `update_library -name`  | 5.35 us   | 5.23 us           | 1.73 us   |
| `get_designs` (50)      | 24.7 us   | 24.7 us           | 16.6 us   |
| `get_designs` (20000)   | 8.4 ms    | 8.5 ms            | 6.8 ms    |

A trace costs about 3.5 us a call, nearly all of it Tcl's: the two C++
savepoint calls together take 0.2 us. A `leave` trace is also handed the
command's result as a string, which costs ~20% on a 20000-element result.
Tracing unregistered helper procs too (`parse_get_args`, ...) roughly
tripled the overhead on `get_*` (16 us for `get_libraries`), so only
registered commands are traced. A C-level command wrapper would avoid both
Tcl costs.

## 2026-12-21 — Building a FlatConnectivity (#481)

`flat_connectivity_benchmark` (Release, mean of 5): a top with N instances
of a block of K chained inverters (hierarchical), and the same cells in the
top itself (flat). `ReadView::connectivity` rebuilds the snapshot after an edit
to a Schematic or its children, so this is what the first query after one
costs.
Machine: AMD Ryzen 9 7950X, WSL2.

| Design                 | Leaf pins | Hash-map net positions | Vector net positions |
| ---------------------- | --------- | ---------------------- | -------------------- |
| hierarchical 10 x 1000   | 20k     | 2.43 ms                | 2.27 ms              |
| hierarchical 100 x 1000  | 200k    | 30.3 ms                | 22.7 ms              |
| hierarchical 1000 x 1000 | 2M      | 255 ms                 | 234 ms               |
| flat 10k cells         | 20k       | 3.39 ms                | 3.01 ms              |
| flat 100k cells        | 200k      | 50.6 ms                | 48.1 ms              |
| flat 1M cells          | 2M        | 683 ms                 | 634 ms               |

Time per pin stays roughly flat with size. A Net's position in its
Schematic, kept in one vector by Net index rather than a hash map per
Schematic, saves 7-25%. The flat design costs more per pin because every
cell is a different object in the database, where the hierarchical one
reads one block's thousand again and again. A full rebuild after an edit
(under a second at a million cells) is kept; patching the snapshot
incrementally would wait for a case where it isn't enough.

## 2026-12-21 — Optimisation loop baseline (#488)

`optimization_loop_benchmark` (Release, 5 passes each): a fake optimiser
makes `edits` edits a pass through `WriteView` (40% resize, 20% pin swap,
20% buffer insertion, 10% NAND2 remap, 10% try-and-revert resize), then a
fake STA reads `ReadView::connectivity(top)` and propagates arrival times
over the whole flat netlist. This is the baseline: the snapshot rebuilds
after any Schematic edit, and with no change feed the STA re-times
everything. Means per pass, in ms. Machine: AMD Ryzen 9 7950X, WSL2.

| Cells | Edits | Pass | Edits | Connectivity | STA |
|---|---|---|---|---|---|
| 10k | 1 | 3.27 | 0.02 | 2.73 | 0.52 |
| 10k | 1000 | 4.93 | 1.27 | 3.05 | 0.61 |
| 100k | 1 | 45.8 | 0.03 | 39.3 | 6.52 |
| 100k | 1000 | 58.1 | 4.41 | 46.7 | 7.05 |
| 1M | 1 | 657 | 0.01 | 493 | 165 |
| 1M | 10 | 677 | 0.40 | 512 | 165 |
| 1M | 100 | 696 | 2.40 | 527 | 166 |
| 1M | 1000 | 726 | 27.3 | 533 | 166 |

An edit costs about 15-30 us; a refresh costs the same whatever was
edited, about 0.7 s at a million cells, so a pass of one edit is 99.99%
refresh. Peak RSS at a million cells is 1.9 GB (netlist, snapshot, undo
history and the STA's arrays). Incremental connectivity and a change feed
for the STA have to take the refresh down to the size of the edit.

## 2026-12-21 — Inverse lists (#486)

`inverse_benchmark` (Release, mean of 5): what `Pin.net`'s inverse,
`Net.pins`, costs Root. Pins four to an Instance and three to a Net.
Machine: AMD Ryzen 9 7950X, WSL2.

| Benchmark | Without a net (not listed) | With a net (listed) |
|---|---|---|
| Create 100k Pins | 24.9 ms | 33.8 ms |
| Create 1M Pins | 554 ms | 835 ms |
| List memory per Pin | — | 30.7 bytes |

| Move a Pin off a Net with N Pins and back | Time |
|---|---|
| N = 100 | 82 ns |
| N = 10k | 101 ns |
| N = 1M | 108 ns |
| (one rename, for comparison) | 53 ns |

Removal stays O(1) whatever the fanout: each Pin's position in its Net's
list is kept in a side array and the last entry moves into the gap. A
create costs about 0.28 us more per listed Pin, mostly the per-Net
`unordered_map` entry and vector growth - the same structure child lists
use. A dense array by Net index would be cheaper but has to cope with a
retired Net's slot being reused.

## 2026-12-21 — Incremental connectivity (#491)

`FlatConnectivity::update` patches the cached connectivity from the change
log as each write ends; `changes_since(version)` names what changed.
`optimization_loop_benchmark` now has `sta:0` (full re-time, as before) and
`sta:1` (an incremental fake STA that re-evaluates, in level order, only
the leaves `changes_since` names and the cones whose arrival changes; its
final worst slack equals a full re-time's in every case). The optimiser
reads `WriteView::connectivity` and drops it before its write ends.
`edits_ms` now includes the patch, which runs inside the write. Release,
mean of 5 passes, ms. The `sta:0` STA times differ from the baseline
because the full STA no longer counts down a cell's inputs from flop
outputs it never counted up (which started some cells before their
inputs were timed).

| Cells | Edits | Pass (sta:0) | Pass (sta:1) | Edits + patch | Connectivity | STA (sta:0) | STA (sta:1) |
|---|---|---|---|---|---|---|---|
| 10k | 1 | 0.93 | 0.09 | 0.07 | 0.21 | 0.51 | 0.03 |
| 10k | 1000 | 4.04 | 4.45 | 3.34 | 0.49 | 0.67 | 1.11 |
| 100k | 1 | 11.0 | 0.81 | 0.39 | 0.20 | 10.3 | 0.42 |
| 100k | 1000 | 22.3 | 21.4 | 9.59 | 1.17 | 13.6 | 11.8 |
| 1M | 1 | 154 | 7.16 | 0.02 | 0.48 | 154 | 7.14 |
| 1M | 10 | 172 | 26.1 | 14.8 | 0.90 | 166 | 11.3 |
| 1M | 100 | 182 | 33.7 | 8.59 | 0.97 | 174 | 25.1 |
| 1M | 1000 | 236 | 146 | 33.2 | 1.85 | 193 | 113 |

- Connectivity per pass at a million cells: 493-533 ms rebuilt, 0.5-2 ms
  patched.
- The incremental STA's floor at a million cells (~7 ms) is its scan of
  every flop for the worst slack; at 1000 edits a pass its cones reach
  much of the logic, since the fake STA has no slack-based cut-off.
- Edits: a pass's edit time varies with when the patch's arrays grow
  (1M/10 edits: 5 ms in one run, 15 ms in the other).
- Peak RSS at a million cells: 1.78 GB (1.93 GB before: a rebuild held the
  old snapshot and the new).
- A full build is slower: `flat_connectivity_benchmark` median 846 ms flat
  at 1M (634 ms before), 311 ms hierarchical 1000x1000 (234 ms), from a
  pin list per net (one allocation each) so a patch can move a pin in
  O(1), and the per-Design leaf counts.
