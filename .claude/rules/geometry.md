---
paths:
  - "src/geometry/**"
  - "src/core/**"
---

# Geometry and core

`src/geometry/` is `Geometry`, a Boost.Geometry wrapper over the database's
`Point`/`Rect`/`Polygon`/`Path`/`Shape`: all static, one header per concern,
each a class `Geometry` derives from, so callers include `geometry.hpp` and
write `Geometry::name`. Nothing here writes to a Root.

- `area_ops.hpp` (booleans, conversions, sizing on a Shape's merged area)
  emits a holed result as exact rects, since `Polygon` can't hold a hole.
- `placement_geometry.hpp` (which view a placed Design resolves to; placement
  world bboxes) and `row_geometry.hpp` (a Row's synthesized footprint) serve
  both `api` and `pipelines`.

`src/core/` is header-only code needed by more than one other module that
isn't geometry: `saved_value_check.hpp`, `flightlines.hpp`
(its index and line types are in `flightline_index.hpp`, free of Boost),
`object_filters.hpp` (the Layers panel's value filters: Placement type/status,
Route use, routing status, SHAPE) and `session_types.hpp` (session state the
SDK also names). Code only one module uses lives in that module.
