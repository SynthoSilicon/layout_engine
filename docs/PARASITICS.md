# Parasitics

Extracted RC networks live in two core classes, so the tools that make them
(an extractor, a SPEF reader, a placement estimate) and the tools that read
them (timing, IR drop, EM, a GUI view) share one format and never call each
other. A reader learns which nets changed from its mutation listener.

Both classes are session-only: `write_db` doesn't save them.

## Classes

**`RcCorner`** (no parent; token `rc_corner:NAME`): one set of extraction
conditions.

| Field | |
|---|---|
| `name` | Unique among RC corners |
| `temperature` | Degrees Celsius (optional) |
| `resistance_scale`, `capacitance_scale`, `coupling_scale` | Factors readers multiply resistances, ground capacitances and coupling capacitances by (optional; unset is 1) |

**`NetParasitics`** (parent `RcCorner`; token `net_parasitics:N`): one net
placement's network at that corner.

| Field | |
|---|---|
| `net` | The net, in the placement it was extracted for (an occurrence reference: `net:u_core/n42`): its canonical segment (see the contract) |
| `source` | What made it: an extractor's name, `spef:<file>`, or `sta_estimate` |
| `node_count` | Nodes are numbered `0 .. node_count-1` |
| `node_pins`, `node_pin_index` | Each pin that is a node (in its placement), and the node it's on |
| `node_ports`, `node_port_index` | The same for the net's ports, when the net is in the current Schematic |
| `node_x`, `node_y` | Each node's location in dbu, or both empty |
| `node_names` | Each node's name (SPEF's `n42:3`), or empty |
| `res_a`, `res_b`, `res_ohms` | One resistor per index: its two nodes and its resistance |
| `cap_node`, `cap_farads` | One ground capacitance per index: its node and value |
| `cc_node`, `cc_other`, `cc_other_node`, `cc_farads` | One coupling capacitance per index: its node, the other net's `NetParasitics` at the same corner, that net's node, and the value |
| `c1`, `r`, `c2` | A reduced pi model (SPEF `*R_NET`): near capacitance, resistance, far capacitance (optional) |

The arrays are shared numeric arrays (`le::SharedArray`): a reader can keep
one after its view closes, and an update replaces the array rather than
changing it.

## Contract

- Values are SI: ohms and farads. Tcl shows and takes them in the session's
  units (`set_user_units`).
- A net that crosses hierarchy is several (placement, Net) segments; its
  object names the canonical one, so producer and reader agree: the highest
  segment, the first by Net name among several in one Schematic
  (`ReadView::connectivity(top)`'s `net_occurrence(net)`, Tcl
  `.canonical_net`). Its pins are the leaf pins of every segment
  (`net_pins(net)`, `get_pins -leaf`).
- Every pin of the net is a node.
- Paired arrays have the same length. Every node index is below
  `node_count`, and every `cc_other_node` is below the other net's.
  `le::edit::check_net_parasitics(root, data)` says what's wrong with a
  network. Edits don't enforce this, since each array updates on its own.
- Resistors join nodes of the same net.
- A coupling capacitance may be given on one side or both. Readers mirror
  it and remove duplicates by (net, node, other net, other node).
- A lumped net is one node per pin, with capacitances and no resistors.
- A producer creates, replaces (`update_net_parasitics`) or deletes a
  net's object at a corner, preferably in batches
  (`create_net_parasitics_batch`). There is at most one per net placement
  and corner. A reader takes the newest it sees.
- A `NetParasitics` whose net placement is gone reads its `net` as unset.

## Building one in C++

`<le/parasitics.hpp>`'s `le::ext::ParasiticsBuilder` collects nodes,
resistors and capacitances, checks the contract, and writes one object:

```cpp
#include <le/parasitics.hpp>

le::ext::ParasiticsBuilder rc;
const uint32_t driver = rc.add_node(), mid = rc.add_node(), load = rc.add_node();
rc.add_pin(driver, driver_pin);                    // le::OccurrenceOf<le::PinId>
rc.add_pin(load, load_pin);
rc.add_resistor(driver, mid, 10.0);
rc.add_resistor(mid, load, 15.0);
rc.add_capacitor(mid, 1e-15);
rc.add_coupling(load, aggressor, 0, 0.2e-15);      // another net's NetParasiticsId
const auto id = rc.create(view, corner, net, "my_extractor");  // a WriteView
```

`rc.data(view.root(), corner, net, source)` gives the `NetParasiticsData`
instead, for a batch or an update.

## Tcl

```tcl
set corner [create_rc_corner -name cworst -temperature 125]
set rc [create_net_parasitics -rc_corner $corner -net net:u_core/n42 -source spef:top.spef \
    -node_count 2 -node_pins {pin:u_core/u1/Y} -node_pin_index {0} \
    -res_a {0} -res_b {1} -res_ohms {0.012} -cap_node {1} -cap_farads {0.002}]
get_net_parasitics -of net:u_core/n42
```

With the default units, `-res_ohms` is in kohm and `-cap_farads` in pF.
