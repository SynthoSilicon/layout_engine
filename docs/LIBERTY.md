# Liberty libraries

`read_liberty` reads Liberty libraries (`.lib`, or `.lib.gz`) into database
objects, which the Tcl commands, the schematic view and timing extensions all
use:

```tcl
read_liberty slow.lib fast.lib      ;# every table: for timing
read_liberty -skip {noise lvf} x.lib ;# less memory
read_liberty -symbols slow.lib      ;# only what each cell does, for its schematic symbol
liberty_report liberty_library:slow
```

- **What is read:** NLDM and CCS timing, CCS and older noise data, LVF and AOCV
  variation, and multi-voltage attributes. Power tables are left out.
  `liberty_report -unsupported` lists what else a library has that isn't read.
- **Errors:** every file is read before anything is made, so an error in one
  makes nothing, and all files' errors are reported together.
- **A library read again:** one with the name of a loaded library replaces it.
- **Not saved, not undone:** `write_db` leaves libraries out and `undo` skips
  them. Read them in each session.
- **The schematic view** draws each cell by name, as the library read last says,
  also after that library is deleted.

From C++, `ReadView::liberty_libraries()` gives the loaded libraries compiled
into an immutable model that is fast to look tables up in, made again only after
a library changes (`<le/liberty.hpp>`).

The objects work with the generated commands: `get_liberty_<type>s` (name
patterns, `-of`, `-filter`), `get_properties` (with paths such as
`.arcs.tables.values`), `report_properties` and `delete_liberty_library`.

## Classes

Made by `read_liberty`. Session-only and not undoable: they
are read again in each session, and `undo` skips them. There are no
`create_`, `update_` or `delete_` commands for them, except
`delete_liberty_library`, which deletes a library and everything in it. Values are
SI. Fields of type time and capacitance read in user units; plain numbers
(table indexes and values, units) read in SI.

| Class | Token | Parent | Children |
|---|---|---|---|
| `LibertyLibrary` | `liberty_library:NAME` | | `cells`, `voltages`, `operating_conditions`, `wire_loads`, `wire_load_selections`, `driver_waveforms`, `ocv_derates` |
| `LibertyVoltage` | `liberty_voltage:LIB/NAME` | LibertyLibrary | |
| `LibertyCell` | `liberty_cell:LIB/CELL` | LibertyLibrary | `pins`, `pin_groups`, `pg_pins`, `arcs`, `sequentials`, `modes`, `generated_clocks`, `ocv_derates` |
| `LibertyPin` | `liberty_pin:LIB/CELL/PIN` | LibertyCell | `tables`, `ccsn_stages` |
| `LibertyPinGroup` | `liberty_pin_group:LIB/CELL/NAME` | LibertyCell | |
| `LibertyPgPin` | `liberty_pg_pin:LIB/CELL/NAME` | LibertyCell | |
| `LibertyArc` | `liberty_arc:<N>` | LibertyCell | `tables`, `ccsn_stages` |
| `LibertyTable` | `liberty_table:<N>` | LibertyArc, LibertyPin, LibertyLibrary, LibertyOcvDerate or LibertyCcsnStage (one of them) | |
| `LibertyCcsnStage` | `liberty_ccsn_stage:<N>` | LibertyPin or LibertyArc (one of them) | `tables` |
| `LibertyOcvDerate` | `liberty_ocv_derate:<N>` | LibertyLibrary or LibertyCell (one of them) | `tables` |
| `LibertySequential` | `liberty_sequential:LIB/CELL/NAME` | LibertyCell | |
| `LibertyMode` | `liberty_mode:LIB/CELL/NAME` | LibertyCell | |
| `LibertyGeneratedClock` | `liberty_generated_clock:LIB/CELL/NAME` | LibertyCell | |
| `LibertyOperatingConditions` | `liberty_operating_conditions:LIB/NAME` | LibertyLibrary | |
| `LibertyWireLoad` | `liberty_wire_load:LIB/NAME` | LibertyLibrary | |
| `LibertyWireLoadSelection` | `liberty_wire_load_selection:LIB/NAME` | LibertyLibrary | |

For example:

```tcl
read_liberty slow.lib
get_liberty_cells -of liberty_library:slow -filter {.area > 2}
get_properties [get_liberty_cells liberty_library:slow INV_X1] .arcs.tables.values
get_liberty_pins -of liberty_cell:slow/INV_X1 -filter {.direction == INPUT}
get_liberty_cells -of liberty_library:slow -filter {.register_class == FLIP_FLOP}
get_properties liberty_cell:slow/DFFR_X1 .sequentials.next_state
```

### LibertyLibrary

| Field | Type | |
|---|---|---|
| `name`, `file`, `delay_model` | string | The library group's name, the file read, `delay_model` |
| `sha256` | string | SHA-256 of the file's contents when it was read, as `sha256sum` prints it: of the decompressed text for a `.gz` file, and with the text of `include_file`s after it |
| `time_unit`, `capacitance_unit`, `voltage_unit`, `current_unit`, `resistance_unit`, `power_unit` | time, capacitance, … | The library's units, read in user units (`1` for a `1ns` library when user time is ns); Liberty's defaults (ns, pF, V, mA, kohm, nW) when not given |
| `distance_unit` | number | The library's distance unit in metres (`1e-6` for `1um`, the default) |
| `nom_process`, `nom_temperature` | number | Nominal process and temperature (°C) |
| `nom_voltage` | voltage | Nominal voltage |
| `input_threshold_pct_rise` … `slew_upper_threshold_pct_fall` | number | The eight delay and slew thresholds (%); 50 and 20/80 when not given |
| `slew_derate_from_library` | number | 1 when not given |
| `default_max_transition` | time | Empty when not given |
| `default_max_capacitance`, `default_input_pin_cap`, `default_output_pin_cap`, `default_inout_pin_cap` | capacitance | Empty when not given |
| `default_max_fanout`, `default_fanout_load` | number | Empty when not given |
| `default_wire_load`, `default_wire_load_mode`, `default_wire_load_selection`, `default_operating_conditions` | string | |
| `k_factor_names`, `k_factor_values` | lists | Every `k_*` attribute, in file order, and its value (stored, not applied) |
| `unsupported_attributes`, `unsupported_counts` | lists | Each group or attribute Layout Engine doesn't read, as `parent/name` (`cell/test_cell`, `pin/driver_type`), and how often it was seen. Power groups (`internal_power`, `leakage_power`) are dropped, not counted |
| `default_ocv_derate_group`, `default_ocv_derate_distance_group` | string | The `ocv_derate` groups of cells that name none (AOCV, and the distance derate of LVF sigma) |
| `ocv_arc_depth` | number | Each arc's AOCV depth unless its cell or timing group gives one; 1 when not given |
| `skipped` | list | Kinds of data left out when it was read: `ccs` when read with CCS skipped (no output current, receiver capacitance or driver waveforms), `noise` when read with noise skipped (no CCS noise stages, noise immunity, propagated noise, steady-state current or resistance, hyperbolic noise or CCB references) |

Templates (`lu_table_template` and the like) aren't objects: each table holds
its own variables and indexes.

### LibertyCell

| Field | Type | |
|---|---|---|
| `name` | string | |
| `area` | number | |
| `dont_use`, `dont_touch`, `is_macro`, `is_pad` | bool | `dont_use`, `dont_touch`, `is_macro_cell`, `pad_cell` |
| `footprint` | string | `cell_footprint` |
| `register_class` | `NONE`, `FLIP_FLOP`, `MASTER_SLAVE`, `LATCH`, `FLIP_FLOP_BANK`, `LATCH_BANK`, `STATETABLE` | From its first `ff`, `latch`, `ff_bank` or `latch_bank` group (`MASTER_SLAVE` when the ff has `clocked_on_also`); `STATETABLE` when it has only a statetable |
| `clock_gating` | string | `clock_gating_integrated_cell` (`latch_posedge`, …); empty when not a clock gate |
| `ocv_derate_group`, `ocv_derate_distance_group` | string | The `ocv_derate` groups it uses: one of its own `ocv_derates`, else the library's; empty for the library's default |
| `ocv_arc_depth` | number | Its arcs' AOCV depth unless a timing group gives one; empty when not given |
| `is_level_shifter`, `level_shifter_type` | bool, `NONE`/`LH`/`HL`/`HL_LH` | |
| `input_voltage_range`, `output_voltage_range` | lists of voltages | Lower and upper bound; empty when not given |
| `is_isolation_cell`, `is_clock_isolation_cell`, `always_on` | bool | |
| `switch_cell_type` | `NONE`, `COARSE_GRAIN`, `FINE_GRAIN` | |
| `retention_cell` | string | Its retention style; empty when not a retention cell |

### LibertyVoltage

A `voltage_map` entry.

| Field | Type | |
|---|---|---|
| `name` | string | The supply's name |
| `voltage` | voltage | |

### LibertyPin

A pin, or one bit of a bus (named `D[3]`).

| Field | Type | |
|---|---|---|
| `name` | string | |
| `direction` | `INPUT`, `OUTPUT`, `INOUT`, `INTERNAL` | `INPUT` when not given |
| `bus`, `bit` | string, integer | The bus or bundle it belongs to, and its bit (`-1` when not a bus bit) |
| `capacitance`, `rise_capacitance`, `fall_capacitance` | capacitance | `capacitance` defaults to the library's default for its direction; rise and fall default to it |
| `rise_capacitance_min`/`_max`, `fall_capacitance_min`/`_max` | capacitance | `rise_capacitance_range`, `fall_capacitance_range`; empty when not given |
| `max_capacitance`, `min_capacitance` | capacitance | Empty when not given |
| `max_transition`, `min_transition`, `min_pulse_width_high`, `min_pulse_width_low`, `min_period` | time | Empty when not given |
| `max_fanout`, `min_fanout`, `fanout_load` | number | Empty when not given |
| `function`, `three_state`, `state_function`, `power_down_function` | string | Boolean expressions, as written; on a bus bit, a bus, bundle or bank of the same width named in it is replaced by its bit, and the expression is stored in canonical form (`IQ` on bus `Q[2]` becomes `IQ[2]`) |
| `internal_node` | string | As written |
| `register_clock`, `register_data`, `register_clear`, `register_preset` | bool | Whether a register's `clocked_on`/`clocked_on_also`/`enable`/`enable_also`, `next_state`/`data_in`, `clear` or `preset` names it |
| `state_variable`, `state_inverted` | string, bool | When its function is just a state variable or internal node (`IQ`, `!IQN`): that name, and whether it is inverted |
| `clock_gate_role` | `NONE`, `CLOCK`, `ENABLE`, `TEST`, `OBSERVE`, `OUTPUT` | Its `clock_gate_*_pin` attribute |
| `is_clock` | bool | `clock : true` |
| `related_power_pin`, `related_ground_pin` | string | As written; each must name a pg_pin of the cell |
| `power_pin`, `ground_pin` | LibertyPgPin | Its rails: the pg_pin `related_power_pin` (`related_ground_pin`) names, else the cell's only `PRIMARY_POWER` (`PRIMARY_GROUND`) pg_pin; empty when there is none or more than one |
| `related_bias_pins` | list of strings | `related_bias_pin`: well pg_pins of the cell |
| `input_signal_level`, `output_signal_level` | string | `voltage_map` names |
| `input_signal_level_high`/`_low`, `output_signal_level_high`/`_low` | voltage | Empty when not given |
| `level_shifter_data_pin`, `level_shifter_enable_pin`, `isolation_cell_data_pin`, `isolation_cell_enable_pin`, `clock_isolation_cell_clock_pin`, `switch_pin`, `always_on` | bool | |
| `isolation_enable_condition`, `switch_function`, `pg_function` | string | Boolean expressions (`pg_function` may name pg_pins) |
| `retention_pin_class`, `retention_disable_value` | `NONE`/`SAVE`/`RESTORE`/`SAVE_RESTORE`, integer | `retention_pin (class, value)`; the value is empty when not given |
| `driver_waveform`, `driver_waveform_rise`, `driver_waveform_fall` | string | The `driver_waveform_name` of the library's `normalized_driver_waveform` used for this pin (both edges, rising, falling); empty for the library's default |
| `hyperbolic_noise_high`, `hyperbolic_noise_low`, `hyperbolic_noise_above_high`, `hyperbolic_noise_below_low` | lists of numbers | A `hyperbolic_noise_*` group's `height_coefficient` (V), `area_coefficient` (V·s) and `width_coefficient` (s), SI; empty when not given |

Its `tables` are the receiver capacitance tables of its `receiver_capacitance`
groups (CCS), each with that group's `when`. Its `ccsn_stages` are its
`ccsn_first_stage` (input and inout pins), `ccsn_last_stage` (output and inout
pins), `input_ccb` and `output_ccb` groups.

### LibertyPinGroup

A bus or bundle. Its bits or members are `LibertyPin`s of the same cell.

| Field | Type | |
|---|---|---|
| `name` | string | |
| `kind` | `BUS`, `BUNDLE` | |
| `bus_type`, `bit_from`, `bit_to` | string, integers | A bus's type and the bit range it gives |
| `direction` | as LibertyPin | |
| `members` | list of strings | Its pins' names, in order (`D[3] D[2] D[1] D[0]` for `bit_from : 3; bit_to : 0`) |

### LibertyPgPin

| Field | Type | |
|---|---|---|
| `name`, `voltage_name`, `user_pg_type`, `physical_connection` | string | As written; `voltage_name` must be in the library's `voltage_map` |
| `pg_type` | `NONE`, `PRIMARY_POWER`, `PRIMARY_GROUND`, `BACKUP_POWER`, `BACKUP_GROUND`, `INTERNAL_POWER`, `INTERNAL_GROUND`, `PWELL`, `NWELL`, `DEEPPWELL`, `DEEPNWELL` | `NONE` when not given |
| `voltage` | voltage | `voltage_name`'s voltage; empty when not given |
| `direction` | as LibertyPin | `INPUT` when not given (a switch's controlled pg_pin is `OUTPUT`) |
| `std_cell_main_rail`, `permit_power_down` | bool | |
| `related_bias_pins` | list of strings | `related_bias_pin`: well pg_pins of the cell |
| `switch_function`, `pg_function` | string | Boolean expressions |

### LibertyArc

One related pin to one pin of a timing group: a group with `related_pin : "A B"`
in a bus of four bits makes eight arcs.

| Field | Type | |
|---|---|---|
| `from_pin` | LibertyPin | The related pin; empty for `min_pulse_width` and `minimum_period` arcs without one |
| `to_pin` | LibertyPin | The pin the timing group is in |
| `related_output_pin` | LibertyPin | For multi-output cells; empty when not given |
| `timing_type` | `COMBINATIONAL` … `RETAINING_FALL` | Every Liberty `timing_type`; `COMBINATIONAL` when not given |
| `timing_sense` | `NONE`, `POSITIVE_UNATE`, `NEGATIVE_UNATE`, `NON_UNATE` | As given; when a combinational arc leaves it out, inferred from the pin's function in the related pin, under the arc's `when` (and through a latch's `data_in` when the function is the latch's state). `NONE` when neither gives one |
| `timing_sense_inferred` | bool | Whether `timing_sense` was inferred |
| `when`, `sdf_cond` | string | As written |
| `mode_name`, `mode_value` | string | `mode (name, value)` |
| `ocv_arc_depth` | number | The timing group's `ocv_arc_depth`; empty when not given (the cell's, else the library's applies) |
| `steady_state_resistance_high`, `_low`, `_above_high`, `_below_low` | resistance | Empty when not given |
| `tied_off` | bool | `tied_off : true`: the timing group only holds a tied-off output's I-V curves and steady-state resistance (no related pin) |
| `active_input_ccbs`, `active_output_ccbs`, `propagating_ccbs` | lists of strings | `active_input_ccb`, `active_output_ccb` and `propagating_ccb`: names of the cell's `input_ccb` and `output_ccb` groups (`propagating_ccbs` is the related pin's input CCB, then the output CCB) |

Its `ccsn_stages` are its timing group's `ccsn_first_stage` and
`ccsn_last_stage` groups. Its noise tables are among its `tables`: noise
immunity (by `INPUT_NOISE_WIDTH` and `TOTAL_OUTPUT_NET_CAPACITANCE`, in volts),
legacy propagated noise height (volts) and width (seconds) (by
`INPUT_NOISE_WIDTH`, `INPUT_NOISE_HEIGHT` and `TOTAL_OUTPUT_NET_CAPACITANCE`),
and steady-state current (by `IV_OUTPUT_VOLTAGE`, in amperes). Polynomial
forms (`orders`, `coefs`) are counted as unsupported and left out.

### LibertyTable

| Field | Type | |
|---|---|---|
| `arc`, `pin`, `library`, `ocv_derate`, `ccsn_stage` | references | Its parent: an arc's timing or noise table, a pin's receiver capacitance, a library's driver waveform, an `ocv_derate` group's factors, or a CCS noise stage's table; the others are empty |
| `kind` | `CELL_RISE`, `CELL_FALL`, `RISE_TRANSITION`, `FALL_TRANSITION`, `RISE_CONSTRAINT`, `FALL_CONSTRAINT`, `RISE_PROPAGATION`, `FALL_PROPAGATION`, `RETAINING_RISE`, `RETAINING_FALL`, `RETAIN_RISE_SLEW`, `RETAIN_FALL_SLEW`, `OUTPUT_CURRENT_RISE`, `OUTPUT_CURRENT_FALL`, `RECEIVER_CAPACITANCE1_RISE`, `RECEIVER_CAPACITANCE1_FALL`, `RECEIVER_CAPACITANCE2_RISE`, `RECEIVER_CAPACITANCE2_FALL`, `NORMALIZED_DRIVER_WAVEFORM`, `OCV_DERATE_FACTORS`, `DC_CURRENT`, `OUTPUT_VOLTAGE_RISE`/`_FALL`, `PROPAGATED_NOISE_HIGH`/`_LOW`, `NOISE_IMMUNITY_HIGH`/`_LOW`/`_ABOVE_HIGH`/`_BELOW_LOW`, `PROPAGATED_NOISE_HEIGHT_*` and `PROPAGATED_NOISE_WIDTH_*` (same four regions), `STEADY_STATE_CURRENT_HIGH`/`_LOW`/`_TRISTATE` | The table group; an LVF group has its base kind (`ocv_sigma_cell_rise` is `CELL_RISE`) |
| `statistic` | `NOMINAL`, `SIGMA`, `MEAN_SHIFT`, `STD_DEV`, `SKEWNESS` | `NOMINAL`, or the LVF group (`ocv_sigma_*`, `ocv_mean_shift_*`, `ocv_std_dev_*`, `ocv_skewness_*`); all are in seconds, skewness being the cube root of the third central moment |
| `sigma_type` | `EARLY_AND_LATE`, `EARLY`, `LATE` | An LVF table's `sigma_type` (`EARLY_AND_LATE` when not given; ignored on constraint tables) |
| `rf_type`, `derate_type`, `path_type` | `RISE_AND_FALL`/`RISE`/`FALL`, `EARLY`/`LATE`, `CLOCK_AND_DATA`/`CLOCK`/`DATA` | An `ocv_derate_factors` table's attributes |
| `template_name` | string | Its template; `scalar` for a single value |
| `variable_1`, `variable_2`, `variable_3` | `INPUT_NET_TRANSITION`, `TOTAL_OUTPUT_NET_CAPACITANCE`, … | Each index's variable, in the template's order; `NONE` past the last |
| `index_1`, `index_2`, `index_3` | lists of numbers | SI (seconds, farads, volts, metres); a table's own `index_*` replaces its template's |
| `values` | list of numbers | SI, row-major: `values[(i * n2 + j) * n3 + k]` is at `index_1[i]`, `index_2[j]`, `index_3[k]`; seconds, except farads for receiver capacitance, amperes for `DC_CURRENT` and steady-state current, volts for noise immunity and propagated noise height, and no unit for AOCV factors |
| `name` | string | A driver waveform's `driver_waveform_name`; empty for the library's default |
| `when` | string | A pin receiver capacitance table's group's `when` |
| `reference_times`, `vector_offsets`, `times`, `currents`, `voltages` | lists | Vector tables only; see below |

Equal arrays are stored once and shared between tables.

**CCS output current** (`OUTPUT_CURRENT_RISE`, `OUTPUT_CURRENT_FALL`): the
table's `vector` groups are packed. `index_1` and `index_2` are the grid every
vector's single input transition and load values make (sorted, SI),
`variable_1` and `variable_2` their variables and `variable_3` `TIME`; `values`
and `index_3` are empty. Grid point `p = i * n2 + j` has its `reference_time`
at `reference_times[p]`, and its times and currents at
`times[vector_offsets[p] .. vector_offsets[p + 1]]` and the same range of
`currents`. A point no vector gives has an empty range. Times are absolute, in
the session's time unit in Tcl (seconds in C++), currents in its current unit
(amperes), positive into the output for a rising one.

**CCS noise vectors** (`OUTPUT_VOLTAGE_RISE`/`_FALL`, `PROPAGATED_NOISE_HIGH`/
`_LOW`) are packed the same way into `voltages` (volts) instead of `currents`.
An output voltage table's grid is input transition by load (`variable_3`
`TIME`); a propagated noise table's is noise height by noise width by load
(`index_1` to `index_3`; its times are the vectors' `index_4`), with grid point
`p = (i * n2 + j) * n3 + k`. `reference_times` is empty unless a vector gives
one.

### LibertyCcsnStage

A CCS noise stage: a `ccsn_first_stage` or `ccsn_last_stage` group of a pin or
a timing group, or a pin's named `input_ccb` or `output_ccb` group. Its
`tables` are its `dc_current` (`DC_CURRENT`, by `INPUT_VOLTAGE` and
`OUTPUT_VOLTAGE`, in amperes), `output_voltage_rise`/`_fall` and
`propagated_noise_high`/`_low` groups.

| Field | Type | |
|---|---|---|
| `pin`, `arc` | references | Its parent; the other is empty |
| `kind` | `FIRST_STAGE`, `LAST_STAGE`, `INPUT_CCB`, `OUTPUT_CCB` | The group |
| `name` | string | An `input_ccb`'s or `output_ccb`'s name; empty for the others |
| `is_needed`, `is_inverting`, `is_pass_gate` | bool | `is_needed` is true when not given; `is_inverting` is required when it is |
| `stage_type` | `NONE`, `PULL_UP`, `PULL_DOWN`, `BOTH` | `NONE` when not given |
| `miller_cap_rise`, `miller_cap_fall` | capacitance | Empty when not given |
| `related_ccb_node`, `when`, `signal_level` | string | As written (`signal_level` is `input_signal_level` or `output_signal_level`) |
| `mode_name`, `mode_value` | string | `mode (name, value)` |

### LibertyOcvDerate

An `ocv_derate` group: AOCV derate factors by `path_depth` and `path_distance`
(each `ocv_derate_factors` a `LibertyTable` of kind `OCV_DERATE_FACTORS`, values
without unit, distances in metres). Under the library, or under a cell for a
group that applies to that cell only. A later group of the same name in the
same place replaces the earlier one.

| Field | Type | |
|---|---|---|
| `name` | string | |

### LibertySequential

An `ff`, `latch` or `statetable` group. An `ff_bank` or `latch_bank` of N bits
gives N of them, one per bit, named and written per bit.

| Field | Type | |
|---|---|---|
| `name` | string | `variable_1` (`IQ`, `IQ[2]` for a bank bit), or a statetable's first internal node |
| `kind` | `FF`, `LATCH`, `FF_BANK`, `LATCH_BANK`, `STATETABLE` | The group |
| `variable_1`, `variable_2` | string | The state variables (`IQ`, `IQN`; `IQ[2]`, `IQN[2]` for bit 2 of a bank) |
| `bank`, `bit`, `bits` | string, integers | A bank bit's bank (as written), bit, and the bank's width; empty, `-1` and `1` otherwise |
| `clocked_on`, `clocked_on_also`, `next_state`, `enable`, `enable_also`, `data_in`, `clear`, `preset` | string | Boolean expressions; in a bank bit, a bus, bundle or bank of the bank's width is replaced by its bit |
| `clear_preset_var1`, `clear_preset_var2` | string | `L`, `H`, `N`, `T` or `X` |
| `input_nodes`, `internal_nodes` | lists of strings | A statetable's nodes |
| `table` | list of strings | A statetable's rows, `inputs : current : next`, one string each |

### LibertyMode

A `mode_definition` group; arcs name it in `mode_name`. A mode or value that only an arc
names is there too, without a `when`.

| Field | Type | |
|---|---|---|
| `name` | string | |
| `values`, `whens`, `sdf_conds` | lists of strings | Each `mode_value`, its `when` and its `sdf_cond`, in the same order |

### LibertyGeneratedClock

A `generated_clock` group: a clock that the cell makes from the one at another of its pins, such as a divider or a PLL.

| Field | Type | |
|---|---|---|
| `name` | string | |
| `clock_pins` | list of strings | `clock_pin`: where the clock is, a bus by its bits |
| `master_pin` | string | The pin with the clock that it is made from |
| `divided_by`, `multiplied_by` | integer | 0 when not given. At most one of these and `edges` is given; with none, the clock has its master's edges |
| `invert` | bool | |
| `duty_cycle` | number | In percent, with `multiplied_by` |
| `edges` | list of integers | The master's edges that make its own, 1 for its first rising one |
| `shifts` | list of times | How much later than each of these edges; empty when not given |

### LibertyOperatingConditions

| Field | Type | |
|---|---|---|
| `name`, `tree_type` | string | |
| `process`, `temperature` | number | |
| `voltage` | voltage | |

### LibertyWireLoad

| Field | Type | |
|---|---|---|
| `name` | string | |
| `resistance`, `capacitance`, `area`, `slope` | number | Per unit length, in the library's units |
| `fanouts`, `lengths` | lists | `fanout_length (fanout, length)` pairs, in order |

### LibertyWireLoadSelection

| Field | Type | |
|---|---|---|
| `name` | string | |
| `min_areas`, `max_areas`, `wire_loads` | lists | `wire_load_from_area (min, max, wire_load)` rows, in order |

## Messages

Errors are raised as Tcl errors (`[LIB-012] file.lib:7: text`); warnings and
info messages are printed.

| Id | Severity | Meaning | What to do |
|---|---|---|---|
| `LIB-001` | error | A syntax error: a missing value, a missing `:` or `(`, an unexpected token, an unbalanced `}`, or the end of the file inside a group. The parser skips to the next `;` or `}` and goes on. | Fix the file at the line given. |
| `LIB-002` | error | A string or `/* */` comment isn't closed before the end of the file. | Close it; the line given is where it starts. |
| `LIB-003` | error | A Liberty file can't be read (missing, or not a regular file). | Check the path. |
| `LIB-004` | error | Parsing stopped after too many errors (100). | Fix the first errors; later ones are often caused by them. |
| `LIB-005` | error | An `include_file` can't be followed: wrong argument count, a file that can't be read (paths are relative to the including file), or nesting deeper than 16. | Fix the path or the nesting. |
| `LIB-006` | error | `define` doesn't have 3 arguments, or `define_group` doesn't have 2. | Fix the definition. |
| `LIB-007` | error | A table names a template that isn't defined before it, or one with a variable Layout Engine doesn't read (power, routing or DFM variables); or a `vector`'s template (CCS output current, CCSN output voltage or propagated noise) has no `time` variable, or not one to three others; or an ordinary table's template has four variables; or an `ocv_derate_factors` template has an axis other than `path_depth` and `path_distance` (or both the same), or a distance group's tables aren't indexed by `path_distance` alone. | Define the template before the cells, or remove the table. |
| `LIB-008` | error | A table's values don't match its indexes: the wrong number of values, an index missing, or an index that isn't strictly increasing. For vector tables (CCS output current, CCSN output voltage and propagated noise): a table with no vectors, vectors with different templates, an output current vector without `reference_time`, with more than one input transition or load value, with times not strictly increasing or a different number of values, or two vectors at the same grid point. Two `normalized_driver_waveform`s with the same `driver_waveform_name` (or both without one). Two LVF tables of the same kind, statistic and `sigma_type` in a timing group. | Fix the table's `index_*` or `values`. |
| `LIB-009` | error | A unit attribute (`time_unit`, `capacitive_load_unit`, `voltage_unit`, `current_unit`, `pulling_resistance_unit`, `leakage_power_unit`, `distance_unit`) isn't a unit of its quantity. | Use a unit such as `1ns`, `(1, pf)`, `1V`, `1mA`, `1kohm`, `1nW` or `1um`. |
| `LIB-010` | error | A `related_pin`, `related_bus_pins` or `related_output_pin` names no pin, bus or bundle of the cell, or a pin group in a bus names no bit of it. | Fix the pin name. |
| `LIB-011` | error | One `read_liberty` call reads two libraries of the same name (the same file twice, or two files with the same library name). A library already loaded isn't an error: the new one replaces it (`LIB-017`). | Read one of them. |
| `LIB-012` | error | A value is of the wrong kind: not a number, not `true`/`false`, an unknown `direction`, `timing_type` or `timing_sense`, a bus with an unknown `bus_type`, or a file with no `library` group; an unknown `sigma_type`, `rf_type`, `derate_type` or `path_type`; an `ocv_derate_factors` without all three of those; or an `ocv_derate` with no `ocv_derate_factors`; a CCS noise stage with `is_needed` true and no `is_inverting`, an unknown `stage_type`, an `input_ccb` or `output_ccb` without a name, or a first stage (or input CCB) on an output pin or a last stage (or output CCB) on an input pin; a `hyperbolic_noise_*` group without all three coefficients; or a `tied_off` timing group with the I-V curve of the other level, or with noise immunity or propagation tables; a `voltage_map` without a name and voltage, or given twice; an unknown `pg_type`, `level_shifter_type` or `switch_cell_type`; a voltage range without two numbers; a `retention_pin` with an unknown class or a disable value other than 0 or 1; or a `related_bias_pin` that isn't a well pg_pin; or a timing group whose `mode` lacks the mode or its value, or that has two different ones; or a `generated_clock` without a name, `clock_pin` or `master_pin`, with more than one of `divided_by`, `multiplied_by` and `edges`, or with values that they can't have. | Fix the value at the line given. |
| `LIB-013` | error | Layout Engine refused one of a library's objects while it was being made (an internal error). Nothing is made. | Report it with the library file. |
| `LIB-014` | error | A Boolean expression (`function`, `three_state`, `state_function`, `power_down_function`, `when`, or an ff, latch or bank attribute) doesn't parse, or is nested more than 1000 deep. | Fix the expression at the line given; names starting with a digit must be quoted. |
| `LIB-015` | error | An expression names something that isn't a pin, state variable or internal node of the cell (a pg pin, for `power_down_function`), or names a whole bus where one bit is meant; or a statetable input node isn't one; or a pin's `driver_waveform*` names a `normalized_driver_waveform` the library doesn't define; or `ocv_derate_group`, `ocv_derate_distance_group` or their library defaults name no `ocv_derate` group of the cell or library; or `active_input_ccb`, `active_output_ccb` or `propagating_ccb` names no `input_ccb` or `output_ccb` of the cell; or a `voltage_name` or signal level isn't in the library's `voltage_map`; or `related_power_pin`, `related_ground_pin` or `related_bias_pin` names no pg_pin of the cell. | Fix the name. |
| `LIB-016` | error | An `ff`, `latch`, `ff_bank`, `latch_bank` or `statetable` group is incomplete or malformed: an ff without `clocked_on` and `next_state`, a latch without `enable`, `clear` or `preset`, a bad bank width or `clear_preset_var`, or a statetable row with the wrong number of values. | Fix the group. |
| `LIB-017` | warning | A library read by `read_liberty` has the name of one already loaded; the loaded one is deleted and replaced, and everything bound to it is recomputed. | None, if you meant to reread it. |
| `LIB-018` | info | `read_liberty -verbose`: a library read has an attribute Layout Engine doesn't read (named `parent/name`, with its count); it is ignored. | None; `liberty_report -unsupported` lists them later. |
