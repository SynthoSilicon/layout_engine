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
| `node_names` | Each node's name, spelled as [SPEF](#spef) spells it (`n42:3`), or empty |
| `res_a`, `res_b`, `res_ohms` | One resistor per index: its two nodes and its resistance |
| `cap_node`, `cap_farads` | One ground capacitance per index: its node and value |
| `cc_node`, `cc_other`, `cc_other_node`, `cc_farads` | One coupling capacitance per index: its node, the other net's `NetParasitics` at the same corner, that net's node, and the value. `cc_other` is unset, and `cc_other_node` 0, for one to neighbours that aren't known |
| `part_instances`, `part_sources`, `part_node_start`, `part_res_start`, `part_cap_start`, `part_cc_start` | For a net [joined from several files](#hierarchical-designs): the blocks whose own files gave a part, each part's source, and where its nodes and elements start. The design's own come before the first. Empty otherwise |
| `c1`, `r`, `c2` | A reduced pi model (SPEF `*R_NET`): near capacitance, resistance, far capacitance (optional) |

The arrays are shared numeric arrays (`le::SharedArray`): a reader can keep
one after its view closes, and an update replaces the array rather than
changing it.

## Contract

- Values are SI: ohms and farads. Tcl shows and takes them in the session's
  units (`set_user_units`).
- A net that crosses hierarchy, or that a Verilog `assign` joins to another
  (a Net's `joined_to`), is several (placement, Net) segments; its
  object names the canonical one, so producer and reader agree: the highest
  segment, and among several in one Schematic a port's net, then the first by
  Net name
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
- One with `cc_other` unset is to other signals' wires that aren't known: an
  estimate before routing knows how much of a wire's capacitance is coupling,
  but not to which nets. Readers scale it as coupling (`coupling_scale`), and
  can't do more with it than treat its far end as ground. It has no other side
  to be a duplicate of. Tcl shows and takes it as `{}`, as it shows one whose
  net's parasitics are gone.
- A lumped net is one node per pin, with capacitances and no resistors.
- A producer creates, replaces (`update_net_parasitics`) or deletes a
  net's object at a corner, preferably in batches
  (`create_net_parasitics_batch`). There is at most one per net placement
  and corner. A reader takes the newest it sees.
- A reader of the network can ignore the `part_*` fields. A tool that
  replaces a network sets its own `source`, which makes any left behind
  meaningless (they count only while it starts with `spef:`).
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
rc.add_coupling(mid, 0.1e-15);                     // neighbours that aren't known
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

## SPEF

`read_spef` and `write_spef` (Tcl), or `WriteView::read_spef(path, options)`
and `write_spef(path, corner)` (C++), read and write SPEF (IEEE 1481), the
usual file form of this data.

```tcl
read_spef -rc_corner cworst top.spef            ;# -> rc_corner:cworst
read_spef -rc_corner cworst -path u_core core.spef
write_spef -rc_corner cworst out.spef
```

```cpp
le::ext::WriteView view = ctx.write("read spef");
const auto report = view.read_spef("top.spef", {.corner = "cworst"});  // std::expected<le::SpefReport, std::string>
```

### Reading

- **Sections.** The header, `*NAME_MAP`, `*D_NET` (`*CONN`, `*CAP`, `*RES`)
  and `*R_NET`'s `*C2_R1_C1`, whose C2 is the near capacitance, so `c1`,
  `r`, `c2` in that order (the first driver's, if there are several). A
  `min:typ:max` value is its typical one. `*PORTS` and `*LOADS` are read
  past; `*INDUC`, `*D_PNET`, `*R_PNET`, `*DEFINE` and `*PDEFINE` are
  ignored, with one warning.
- **Names** are found from the current Schematic. A net may be named by any
  of its segments; its object names the canonical one. A `*I` is a leaf
  pin, a `*P` a top port; a pin or port that only `*CAP` or `*RES` names is
  found too. A `/` that is part of an Instance or Net name may be escaped
  or not, as long as the file always spells it the same way.
- **Not incremental.** A read first clears the RC of what the file
  describes, whatever made it and including nets the file doesn't have,
  then fills it in from the file. Other corners keep theirs, and so do
  other levels of a [hierarchical design](#hierarchical-designs).
- **`-path u_core`** reads a block's own file: every name is below that
  instance, and its `*P` entries are the instance's pins.
- **Nodes** are numbered as the `*CONN` entries come, then the others in
  name order. `node_names` spells them one way whatever the file declares:
  `/`, `:` and `[ ]` as divider, delimiter and bus delimiters, and a
  backslash before any other character that isn't a letter, digit or `_`.
- **Locations** are kept if every node of the net has one and a Technology
  gives dbu. A block's file has its own origin, so its nodes get none.
- **Coupling capacitances** between the same two nodes are added up. One to
  a net or node not in the file becomes a ground capacitance.
- **Errors.** A syntax or unit error is reported as `file:line: what`.
  After any error nothing is read and the RC already there stays. A read is
  one undo step.

These are warnings, each with a count (and in `le::SpefReport`):

| Message | Meaning |
|---|---|
| `N net(s) aren't in the design, skipped` | No Net of that name below the current Schematic (or `-path`) |
| `N section(s) name a net an earlier one gave, skipped` | Two names for one net in a flat file, or the same name twice |
| `N connection(s) aren't a leaf pin or port on their net, read as plain nodes` | The node is kept, without a pin. Also a pin the net already has under another spelling |
| `N coupling capacitance(s) reach nets or nodes not in the file, grounded` | |
| `ignored N inductor(s) and N physical-net or *DEFINE section(s)` | |

### Hierarchical designs

A block's file gives the RC from the block's pins inward, and the file of
the level above gives the rest. The two parts join at the block pin: `*P O`
in `m1`'s file and `*I m1:O` in the file above are one node, `m1:O`.

```tcl
read_spef top.spef                 ;# the top level, up to the blocks' pins
read_spef -path m1 mid.spef        ;# inside m1
read_spef -path m2 mid.spef        ;# the same block, placed again
```

- Files can be read in any order, with the same result, and a block may
  have blocks with files of their own.
- Reading a file again replaces its own level only.
- A block pin with RC on one side only is counted in the log until the
  other file is read (`le::SpefReport::open_nets`).
- A coupling capacitance between two levels is a ground capacitance on each
  net, since neither file has the other's net.
- A net that passes through a block is several nets in the file above,
  which are all read as parts of the one net.

These are errors, whichever file comes second. Nothing is read, and the RC
already there stays:

- **RC extracted flat, and a block's own.** If the level above already has
  RC inside a block (of any net), the block's would count twice. A flat file
  is fine by itself, without files for its blocks. Another tool's networks
  count as flat if they have pins inside the block.
- **A reduced model** (`*R_NET`) of a net that another file has a part of,
  since it has no pin to join at.

### Writing

Files are in 1 NS, 1 FF, 1 OHM and 1 HENRY, with `/`, `:` and `[ ]`. A node
is written as its pin (`inst:pin`) or port, else by its `node_names` entry
if that names a node of the net, else as `net:N`. An object with only a pi
model is an `*R_NET`; one that also has a network is a `*D_NET` of the
network. SPEF has one pin per node, so a second pin on a node is written as
a node of its own, joined by a 0 ohm resistor. Reading a written file gives
the same objects, with capacitances to within rounding. A net joined from
several files is written whole, so the file is flat: the network reads back
the same, but its nodes are numbered anew and it has no `part_*`. SPEF can't
say that a coupling's neighbours aren't known: such a one is written as a
capacitance to ground, as is one to a net that the file doesn't have, and a
warning says how many there are.

`*R_NET` sections list `*CONN`, which SPEF doesn't have there, so that the
pins read back.
