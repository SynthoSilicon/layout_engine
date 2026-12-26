# Global routes

A global route is a router's plan for one net before detailed routing:
which layers it uses, where it goes and where it changes layer. Global routes
live in one core class, `GlobalRoute`, so the tools that make them and those
that read them (an RC estimate, a view) share one format and never call each
other.

They aren't finished wiring, which is `Route` and `Wire`: `write_def` leaves
them out. They last for the session: `write_db` doesn't save them.

## Class

**`GlobalRoute`** (parent `Layout`; token `global_route:N`): one net
placement's route.

| Field | |
|---|---|
| `net` | The net, in the placement it was routed for (an occurrence reference): its canonical segment, as for [`NetParasitics`](PARASITICS.md#contract) |
| `source` | What made it: a router's name |
| `layers` | The routing layers it uses, from the lowest up, each once |
| `wire_layer`, `wire_x1`, `wire_y1`, `wire_x2`, `wire_y2` | One wire per index: its layer, as an index into `layers`, and the two ends of its centre line |
| `wire_width` | Each wire's width, or empty |
| `via_x`, `via_y`, `via_from`, `via_to` | One via per index: its place, and the lowest and highest layer it joins, as indices into `layers` |
| `via_cuts` | How many cuts each via has on every cut layer, or empty for one each |

## Contract

- Coordinates are the layout's own, in dbu in C++ and microns in Tcl.
- Wires are straight, horizontal or vertical, and have a length. They usually
  run between the middles of the router's grid cells, on no particular track.
- With `wire_width` empty, a wire has its layer's width in the net's
  non-default rule, else the layer's own.
- Wires on one layer are joined where they touch: at an end, along each other
  or where they cross. Layers are joined only by vias. A via through several
  layers also joins the wires it meets on those between.
- A route is one connected piece.
- Pins aren't in it, and the route may stop short of them: a reader joins each
  pin to the nearest point.
- A net the router left out, or whose pins are all in one grid cell, has no
  `GlobalRoute`.
- There is at most one per net placement and layout. A router replaces or
  deletes the one that's there.
- Nothing changes a route when a cell moves or a net gains a pin. Whoever wrote
  it has to route the net again.

`le::edit::check_global_route(root, data)` says what's wrong with a route.
Edits don't enforce it, since each array can be updated on its own.

## Building one in C++

`<le/global_route.hpp>`'s `le::ext::GlobalRouteBuilder` lists the layers,
checks the contract, and writes one object:

```cpp
#include <le/global_route.hpp>

le::ext::GlobalRouteBuilder route;
route.add_wire(m2, {1000, 1000}, {4000, 1000});
route.add_via(m2, m3, {4000, 1000});               // or up through a stack: add_via(m2, m6, ...)
route.add_wire(m3, {4000, 1000}, {4000, 9000});
const auto id = route.create(view, layout, net, "my_router");  // a WriteView
```

`route.data(view.root(), layout, net, source)` gives the `GlobalRouteData`
instead, for `create_global_route_batch` or an update.

## Tcl

```tcl
create_global_route -layout [current_layout] -net net:u_core/n42 -source script \
    -layers {layer:M2 layer:M3} \
    -wire_layer {0 1} -wire_x1 {1 4} -wire_y1 {1 1} -wire_x2 {4 4} -wire_y2 {1 9} \
    -via_x {4} -via_y {1} -via_from {0} -via_to {1}
get_global_routes -of net:u_core/n42
```
