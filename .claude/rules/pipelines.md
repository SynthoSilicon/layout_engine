---
paths:
  - "src/pipelines/**"
---

# Render pipeline

One oneTBB `flow::graph` (`ViewRenderPipeline`, design in
`plans/PIPELINE_REFACTOR.md`): `LayerGenerationStage` ->
`HierarchyResolverStage` -> `ViewportCullStage` -> `RasterizeBlend2DStage` ->
`ComposeStage`. Every stage is a `MemoizingStage` (`tbb_core.hpp`) that
recomputes only when its input version or the options it reads
(`options_did_change`) change. `ViewRenderOptions` (`pipeline_options.hpp`) is
the one shared options type; a stage's dependencies travel in `data`, not
`options`.

- **`HierarchyResolverStage`** walks `Placement -> Design` from the top, one
  hop per unit of `hierarchy_depth`, resolving each Abstract/Layout once
  however often it's placed. After an edit it updates from the Root change
  log: a node's shapes are immutable shared `ViewShapeChunk`s (a Layout's
  fixed chunks plus spatial tiles of ~2000 routes/placements) and only touched
  chunks rebuild; anything it can't place falls back to a full resolve
  (`last_compute_was_incremental()`).
  - Classes with `render=` (`generated/pipelines/renderable_classes.hpp`) each
    get a fixed chunk after the core four (spatial tiles with `tiled=True`)
    and a pseudo-row; `per_layer=True` also gives a column on every physical
    layer's row, the pseudo-row keeping shapes with no such layer. Nothing
    core is hand-written per class.
  - Chunks carry `ChunkSources`, so Layout-view selection queries the last
    resolved render tree (`resolved_output()`, selection.cpp's
    `layout_candidates`) instead of scanning the Layout.
- **`ViewportCullStage`** prunes to the viewport with per-node spatial indexes;
  sub-pixel placements are culled whole. It also applies the Layers panel's
  value filters (`hidden_objects`): hidden placements aren't descended into,
  and cached per-chunk `ChunkVisibility` masks tell Rasterize what to skip, so
  a toggle never re-resolves.
- **`RasterizeBlend2DStage`** rasterizes each node's own shapes to a `BLImage`
  and records their labels (`NodeLabel`). **`ComposeStage`** composites
  children, draws every label upright once per visible instance big enough to
  read, then the core overlays, then extensions' (`extension_overlays`).
- `via_shapes.hpp` expands vias/via arrays at render time; `draw_helpers.hpp`
  holds style constants and shared drawing helpers.
- `view_style.hpp`: `ViewLayerSet`/`ViewLayer`, the rendering-layer concept,
  distinct from LEF/DEF layers. `ViewLayerPurpose` is generated from
  `schema.py`'s `purposes` (`codegen --target render`): columns per physical
  Layer, plus pseudo-rows with no Layer. Its raw ordinals never leave the
  process: the GUI, Tcl and anything persisted use its label
  (`kViewLayerPurposes`). Each Layer has one palette color shared by its
  columns, told apart by `FillPattern`; user-picked colors
  (`LeHandle::layer_color_overrides`) go on top.
- `pipelines.cpp` is the module's one compiled TU (the bundled font, from
  `LE_FONT_DIR` = `assets/fonts/`).
