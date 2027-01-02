---
paths:
  - "src/liberty/**"
  - "src/api/liberty_ops.*"
---

# Liberty libraries

User documentation, with every class and message: `docs/LIBERTY.md`.

- `builder.*`: `build_file`/`build_text` turn a file, through `src/io`'s
  parser, into `LibraryBuild` lists of database data without touching a
  session, and `build_files` many in parallel, in file order. Values are SI
  doubles (library value times unit, so tests can compare exactly); equal
  arrays are shared.
- `api/liberty_ops.*`: `load_libraries(view, builds, paths)` checks every build,
  deletes loaded libraries of the same names, creates the new ones
  (`create_library`, one batch per class) and adds what their cells do to
  `LeHandle::cell_logic`. The classes aren't undoable, so a failed view leaves
  them: delete a half-made library by hand.
- `compiled.*`: the immutable `CompiledLibraries` that timing reads, from
  `Read/WriteView::liberty_libraries`. `LeHandle::liberty_libraries` keeps it by
  `Root::serial()` and the change log's sequence, and keeps each library that
  nothing in the log can be about. Read tables through
  `CompiledTable::lookup(TableArgs)`, which follows the template's index order.
  A new compiled field goes into its `operator==`, which the saved-value check
  uses (defaulted but for `CompiledPin` and `CompiledLibrary`).
- To read a new group or attribute, handle it in the builder (else it is
  counted in `unsupported_attributes`), and add its field in `schema.py`
  (session-only: no version bump) and its row in `docs/LIBERTY.md`.
- Tests read the synthetic libraries in `tests/data`, which
  `tests/gen/gen_liberty.py` writes (a ctest checks they match); extensions'
  tests use them too. The `Bench*` tests need
  `LIBERTY_BENCH_DATA=<layout_engine>/test_data/ISPD22__final_benchmarks`.
  `BenchNangate45Read`'s time limit is for a Release build.

CCS: `LibertyTable` has three parents, exactly one set:
an arc (timing tables, CCS output current, arc receiver capacitance), a pin
(its `receiver_capacitance` groups, each table keeping the group's `when`) or
the library (`normalized_driver_waveform`, named by `driver_waveform_name`).
Output current `vector`s are packed into one table on their (slew, load) grid:
`reference_times`, `vector_offsets` (n + 1 entries), `times`, `currents`; read a
vector with `CompiledTable::vector(i, j)`. `BuildOptions::skip_ccs` leaves all
CCS data out and lists `ccs` in `LibertyLibrary.skipped` (`read_liberty -skip
ccs`). The synthetic `sta_tt_0p9v_ccs.lib` has the NLDM library's
tables plus CCS data whose vectors are triangles of charge exactly C·V;
`LibertyCcs.BenchNangate45Ccs` measures Nangate45's CCS data.

LVF and AOCV: an LVF table keeps its base kind with a
`statistic` (`ocv_sigma_cell_fall` is CELL_FALL, SIGMA) and a `sigma_type`;
`CompiledArc::table(kind)` is always the nominal one, `variation(kind,
statistic, late)` the LVF one. `ocv_derate` groups are `LibertyOcvDerate` under
the library or a cell (no name index: two parents); their factor tables are
LibertyTable of kind OCV_DERATE_FACTORS. `CompiledCell::ocv_derate` and
`ocv_derate_distance` are the resolved groups (indices into
`CompiledLibrary::ocv_derates()`), `CompiledOcvDerate::factor` the clamped,
most specific lookup, and `CompiledArc::ocv_arc_depth` the resolved depth. Test
data: `sta_tt_0p9v_ocv.lib`.

Noise: CCS noise groups (`ccsn_first_stage`,
`ccsn_last_stage`, `input_ccb`, `output_ccb`) are `LibertyCcsnStage` under a pin
or an arc, with LibertyTable children: `DC_CURRENT` (2-D) and the vector kinds
`OUTPUT_VOLTAGE_*` and `PROPAGATED_NOISE_*`, packed like CCS output current
but into `voltages`; `make_ccs_table` packs grids of one to three axes
(propagated noise is height × width × load, times in `index_4`), so `Template`
holds four variables. Legacy noise tables (noise immunity, propagated noise
height/width, steady-state current) are arc tables; `steady_state_resistance_*`,
`tied_off` and the CCB references are arc fields, `hyperbolic_noise_*` pin
fields. `BuildOptions::skip_noise` leaves all of it out (`noise` in `skipped`).
Read it compiled through `CompiledPin`/`CompiledArc::ccsn_stages`,
`CompiledPin::ccb(name)` and `CompiledTable::vector(i, j, k)`. Test data:
`sta_tt_0p9v_noise.lib`. Nangate45 has no noise data.

Multi-voltage: `voltage_map` entries are
`LibertyVoltage` objects; `pg_type` is an enum and a pg_pin's `voltage` comes
from its `voltage_name`. Each pin's `power_pin`/`ground_pin` reference its
pg_pins (`related_power_pin`/`related_ground_pin`, else the cell's only
primary power/ground pg_pin), so `create_library` makes pg_pins before pins.
Names a pin or pg_pin gives (rails, bias pins, voltage names, signal levels)
are checked once the cell (or, for voltages, the library) ends. Compiled:
`CompiledCell::pg_pins`, `rail_voltage(pin, power)`, the cell flags, and
`CompiledLibrary::voltage(name)`. The variant `sta_tt_0p9v_mv.lib` adds the
cells of `mv_cells()` (level shifters, isolation, header switch, retention,
always-on, back-bias) on two supplies.

Modes: `CompiledCell::modes` has a cell's `mode_definition` groups, and an arc's
`mode` and `mode_value` are indices into them (-1: an arc of every mode). The
builder adds the modes that only an arc names (`define_mode`). Arcs can differ in
nothing but their mode, so whatever matches arcs between cells has to compare it.
`CompiledCell::generated_clocks` has the clocks a cell makes (`generated_clock`).

Functions and sequentials: the expressions are
`src/io`'s `Function`. The builder checks every
expression's names once the cell is complete, expands banks to one
`LibertySequential` per bit (renaming bus, bundle and bank names to the bit),
derives pin roles and `register_class`, and infers a missing combinational
`timing_sense` with `arc_timing_sense`. The Nangate45 bench
(`LibertySequential.BenchNangate45Unateness`) checks inference against every
declared sense; run it after changing either.
