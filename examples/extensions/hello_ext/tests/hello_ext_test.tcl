# Runs through le_shell with every configured extension loaded (tcl_tests);
# any error fails the test.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

proc expect_error {what script pattern} {
    if {![catch {uplevel 1 $script} message]} {
        error "$what: expected an error, got \"$message\""
    }
    if {![string match $pattern $message]} {
        error "$what: error \"$message\" doesn't match \"$pattern\""
    }
}

expect "starting libraries" [hello_library_count] 0
hello_add_library world
expect "after adding a library" [hello_library_count] 1
expect "libraries counted" [hello_libraries_added] 1
expect "library name" [get_libraries -filter {.name == hello_world}] library:hello_world

# A computed property that reads hello_ext's own state, set by the command.
expect "a property from state" [get_properties library:hello_world .hello_added_order] 1
expect "in every property" [dict get [get_properties library:hello_world] hello_added_order] 1
expect "a filter on it" [get_libraries -filter {.hello_added_order == 1}] library:hello_world
expect "a filter past it" [get_libraries -filter {.hello_added_order > 1}] {}
# report_properties prints: catch what it puts.
rename ::puts ::_hello_real_puts
set printed {}
proc ::puts {args} { append ::printed [lindex $args end] "\n" }
try {
    report_properties library:hello_world
} finally {
    rename ::puts {}
    rename ::_hello_real_puts ::puts
}
if {![regexp {hello_added_order:\s+1\n} $printed]} {
    error "report_properties doesn't show hello_added_order: $printed"
}

# The state changes without the database changing: every read sees it.
hello_forget_added
expect "gone from the property" [get_properties library:hello_world .hello_added_order] {}
expect "gone from every property" [dict exists [get_properties library:hello_world] hello_added_order] 0

# Adding the library was one undo step.
undo
expect "after undo" [hello_library_count] 0

# Help is registered like a core command's.
if {![string match "*hello_<name>*" [man hello_add_library]]} {
    error "hello_add_library has no help"
}
if {[lsearch -exact [info commands hello_*] hello_add_library] < 0} {
    error "hello_add_library isn't a command"
}

# The raw command from the TCL_INIT hook.
expect "hello_ext_info" [hello_ext_info] "hello_ext 0.1.0"

if {![catch {hello_add_library ""}]} {
    error "an empty library name should fail"
}
# HelloNote, the extension's own database class, gets the generated commands
# and is saved with the design.
create_library -name notes_lib
set note [create_hello_note -library library:notes_lib -body "route the clock first"]
expect "notes" [get_hello_notes -of library:notes_lib] $note
expect "note body" [dict get [get_properties $note] body] "route the clock first"
set path /tmp/hello_ext_test_[pid].led
write_db $path
delete_library library:notes_lib
expect "notes after deleting their library" [llength [get_hello_notes]] 0
read_db $path
file delete $path
expect "notes read back" [llength [get_hello_notes -of library:notes_lib]] 1

# HelloMarker owns Shapes: create_shape takes -hello_marker like any core
# owner flag.
create_technology -database_units_microns 1000
create_design -library library:notes_lib -name marked
set layout [create_layout -design design:marked]
current_layout $layout
set marker [create_hello_marker -layout $layout -name clock_root]

# A marker's name is unique within its layout, so it is the marker's id
# there: get_hello_markers finds it by name, and a duplicate is refused.
expect "the marker's id is its name" $marker hello_marker:clock_root
expect "found by name" [get_hello_markers -of $layout clock_root] $marker
expect "found by name in the current layout" [get_hello_markers clock_*] $marker
if {![catch {create_hello_marker -layout $layout -name clock_root}]} {
    error "a second clock_root marker in one layout should fail"
}
create_design -library library:notes_lib -name other
set other_layout [create_layout -design design:other]
create_hello_marker -layout $other_layout -name clock_root
expect "the same name in another layout" [llength [get_hello_markers -of $other_layout clock_root]] 1

set shape [create_shape -hello_marker $marker -purpose DEBUG -rects {{{0 0} {2 1}}}]
expect "the marker's shapes" [get_shapes -of $marker] $shape

# A marker is drawn in the layout, so select takes its token and selects it
# whole, and get_selection gives the token back.
deselect_all
select $marker
expect "a selected marker" [get_selection] $marker
deselect_all
select [list $marker]
expect "a marker from a list" [get_selection] $marker
deselect_all
expect_error "an unknown marker" {select hello_marker:nope} "select: failed to select*"
expect_error "a class that isn't drawn" {select library:notes_lib} "select: unrecognized token*"
expect "nothing selected after the errors" [get_selection] {}
le_repl_eval "delete_hello_marker $marker"
expect "the marker is gone" [llength [get_hello_markers -of $layout]] 0
expect_error "the shape went with its marker" {get_properties $shape} "get_properties: \"$shape\" names no object*"

# hello_add_marker acts on the current layout, as one undo step.
hello_add_marker reset_root
expect "a marker on the current layout" [dict get [get_properties [get_hello_markers -of $layout]] name] reset_root
undo
expect "the marker is undone" [llength [get_hello_markers -of $layout]] 0

# A HelloNetNote is deleted with its net, and comes back with one undo.
set nn_schematic [create_schematic -design [create_design -library [create_library -name net_notes_lib] -name top]]
current_schematic $nn_schematic
create_net -schematic $nn_schematic -name VDD
set nn [create_hello_net_note -net net:VDD -body "keep it short"]
delete_net net:VDD
expect "net notes after delete_net" [llength [get_hello_net_notes]] 0
expect_error "a deleted net's note's properties" {get_properties $nn} "get_properties: \"$nn\" names no object*"
if {![catch {update_hello_net_note $nn -body "gone"}]} {
    error "a deleted net's note can still be updated"
}
undo
expect "net note after undo" [dict get [get_properties $nn] body] "keep it short"

# hello_mark is a mode hello_ext registered: set_mode switches to it by name
# and a core mode leaves it; an unknown mode's error lists it.
expect "starting mode" [get_mode] select
set_mode hello_mark
expect "extension mode" [get_mode] hello_mark
set_mode edit
expect "back to a core mode" [get_mode] edit
expect_error "an unknown mode" {set_mode no_such_mode} "*hello_mark*"
expect "unknown mode changes nothing" [get_mode] edit
set_mode select

# A time field set from Tcl in the session's unit (ns) is stored in
# seconds; set_user_units changes what's shown, not what's stored.
set delay_lib [create_library -name delay_lib]
set delay [create_hello_delay -library $delay_lib -name d1 -delay 1.5 -load 2]
expect "a delay in ns" [expr {[get_properties $delay .delay] == 1.5}] 1
expect "a load in pF" [expr {[dict get [get_properties $delay] load] == 2}] 1
expect "filtered in ns" [get_hello_delays -of $delay_lib -filter {.delay < 2}] $delay
set_user_units -time ps -capacitance fF
expect "a delay in ps" [expr {[get_properties $delay .delay] == 1500}] 1
expect "a load in fF" [expr {[get_properties $delay .load] == 2000}] 1
expect "filtered in ps" [get_hello_delays -of $delay_lib -filter {.delay < 2}] {}
update_hello_delay $delay -delay 750
set_user_units -time ns -capacitance pF
expect "set in ps" [expr {[get_properties $delay .delay] == 0.75}] 1
expect "the units" [dict get [get_user_units] time] ns

# Lists of a physical quantity (a shared array or a plain list) convert
# every element the same way.
proc close_lists {got want} {
    if {[llength $got] != [llength $want]} { return 0 }
    foreach g $got w $want {
        if {abs($g - $w) > 1e-9 * abs($w)} { return 0 }
    }
    return 1
}
set table [create_hello_delay -library $delay_lib -name d2 -delay 1 -slews {0.01 0.05 0.2} -loads {0.001 0.004}]
expect "slews in ns" [close_lists [get_properties $table .slews] {0.01 0.05 0.2}] 1
expect "loads in pF" [close_lists [dict get [get_properties $table] loads] {0.001 0.004}] 1
set_user_units -time ps -capacitance fF
expect "slews in ps" [close_lists [get_properties $table .slews] {10 50 200}] 1
expect "loads in fF" [close_lists [get_properties $table .loads] {1 4}] 1
update_hello_delay $table -slews {20 100} -loads {8}
set_user_units -time ns -capacitance pF
expect "slews set in ps" [close_lists [get_properties $table .slews] {0.02 0.1}] 1
expect "loads set in fF" [close_lists [get_properties $table .loads] {0.008}] 1
expect_error "a bad unit" {set_user_units -time furlongs} "*isn't a time unit*"

# An unset optional number reads as empty, not 0, and equals only {}.
set unset_delay [create_hello_delay -library $delay_lib -name unset_load -delay 1]
expect "an unset load" [get_properties $unset_delay .load] {}
expect "in the property dict" [dict get [get_properties $unset_delay] load] {}
expect "not equal to 0" [get_hello_delays -of $delay_lib -filter {.name == unset_load && .load == 0}] {}
expect "equal to {}" [get_hello_delays -of $delay_lib -filter {.name == unset_load && .load == {}}] $unset_delay
expect "never ordered" [get_hello_delays -of $delay_lib -filter {.name == unset_load && .load < 1000}] {}
# update -<field> {} unsets an optional field; undo sets it again.
update_hello_delay $unset_delay -load 3
update_hello_delay $unset_delay -load {}
expect "cleared by {}" [get_properties $unset_delay .load] {}
undo
expect "undo sets it again" [expr {[get_properties $unset_delay .load] == 3}] 1
update_hello_delay $unset_delay -delay 2
expect "left out, unchanged" [expr {[get_properties $unset_delay .load] == 3}] 1
delete_hello_delay $unset_delay

# Session-managed results: checked by hello_ext, with no update_hello_run,
# a read-only slack, and outside undo history.
set run [create_hello_run -name nightly]
set result [create_hello_result -run $run -slack -0.25 -note late]
expect "a result's slack" [expr {[dict get [get_properties $result] slack] == -0.25}] 1
expect_error "a refused create" {create_hello_result -run $run -slack 0 -note bad} "*can't be \"bad\"*"
expect_error "slack is read-only" {update_hello_result $result -slack 1} "*-slack*"
update_hello_result $result -note met
expect "an update" [dict get [get_properties $result] note] met
if {[info commands update_hello_run] ne {}} {
    error "update_hello_run exists, though HelloRun has tcl_update=False"
}
create_library -name before_results
set run2 [create_hello_run -name weekly]
undo
expect "undo skips the run" [get_hello_runs -filter {.name == weekly}] $run2
expect "undo took the library back" [get_libraries -filter {.name == before_results}] {}
update_hello_result $result -note keep
expect_error "a refused delete" {delete_hello_result $result} "*marked \"keep\"*"

# A 32-bit length crosses Tcl in microns, a list of bools as a Tcl list, and
# a struct holding text has no flag.
create_library -name sketches
set sketch [create_hello_sketch -library library:sketches -margin 1.5 -visible {true 0}]
expect "the plural" [get_hello_sketches] $sketch
expect "a margin in microns" [expr {[dict get [get_properties $sketch] margin] == 1.5}] 1
expect "an optional gap left out" [dict get [get_properties $sketch] gap] {}
expect "a list of bools" [get_properties $sketch .visible] {true false}
update_hello_sketch $sketch -gap 0.25 -visible {0 off true}
expect "a new one" [get_properties $sketch .visible] {false false true}
update_hello_sketch $sketch -visible [get_properties $sketch .visible]
expect "it takes what it shows" [get_properties $sketch .visible] {false false true}
undo
expect_error "a word that isn't a bool" {update_hello_sketch $sketch -visible {true maybe}} "*expected boolean value*maybe*"
expect "the margin is unchanged" [expr {[dict get [get_properties $sketch] margin] == 1.5}] 1
expect "a gap in microns" [expr {[dict get [get_properties $sketch] gap] == 0.25}] 1
undo
expect "undo unsets the gap" [dict get [get_properties $sketch] gap] {}
update_hello_sketch $sketch -switches {{0 on} {1 0} {2 true}}
expect "structs with a bool" [get_properties $sketch .switches] {{0 true} {1 false} {2 true}}
expect_error "an outline that isn't a whole number" {update_hello_sketch $sketch -switches {{1.5 on}}} "*outline 1.5 is not an integer*"
expect_error "an outline too large" {update_hello_sketch $sketch -switches {{3000000000 on}}} "*is not an integer*"
expect "the switches are unchanged" [get_properties $sketch .switches] {{0 true} {1 false} {2 true}}
expect_error "a margin too long for 32 bits" {update_hello_sketch $sketch -margin 1e9} "*margin: * um is too long*"
expect_error "a gap too long, in a new one" {create_hello_sketch -library library:sketches -margin 1 -gap -1e9} "*gap: * um is too long*"
expect "the margin is still unchanged" [expr {[dict get [get_properties $sketch] margin] == 1.5}] 1
expect_error "a struct with text" {update_hello_sketch $sketch -traces {}} "*-traces*"

# Defaults: a field with one takes it when its flag is left out, and the
# flag is optional; given flags override them.
set corner [create_hello_corner -name typ]
set props [get_properties $corner]
foreach {field want} {enabled true temperature 25 supply 0.9 paths 10 process typical direction OUTPUT derate 1} {
    expect "$field left out" [dict get $props $field] $want
}
set corner [create_hello_corner -name ff -enabled false -temperature -40 -supply 1.1 -paths 3 -process fast -direction INPUT -derate 0.95 -signoff true]
set props [get_properties $corner]
foreach {field want} {enabled false temperature -40 supply 1.1 paths 3 process fast direction INPUT derate 0.95 signoff true} {
    expect "$field given" [dict get $props $field] $want
}
# A root-level class with a current object: get_hello_corners lists every
# one, with or without a current one.
expect "every corner, none current" [lsort [get_hello_corners]] {hello_corner:ff hello_corner:typ}
current_hello_corner hello_corner:typ
expect "the current corner" [current_hello_corner] hello_corner:typ
expect "every corner, one current" [lsort [get_hello_corners]] {hello_corner:ff hello_corner:typ}
expect "a bool default in -filter" [get_hello_corners -filter {.enabled}] hello_corner:typ
expect "an unset optional bool is empty" [dict get [get_properties hello_corner:typ] signoff] {}
expect "and only equals {}" [get_hello_corners -filter {.signoff == {}}] hello_corner:typ
expect "a set one" [get_hello_corners -filter {.signoff}] hello_corner:ff
expect "!unset" [get_hello_corners -filter {!.signoff}] hello_corner:typ
update_hello_corner hello_corner:ff -signoff {} -derate {}
expect "a cleared bool" [dict get [get_properties hello_corner:ff] signoff] {}
expect "a cleared double with a default" [dict get [get_properties hello_corner:ff] derate] {}
undo
expect "both back" [dict get [get_properties hello_corner:ff] signoff] true
if {![string match "*an empty value clears it*" [man update_hello_corner]]} {
    error "update_hello_corner's help doesn't say {} clears an optional field"
}
# Read again after a units change: the table isn't kept from before it.
set_user_units -voltage mV
expect "a default in user units" [dict get [get_properties hello_corner:typ] supply] 900
set_user_units -voltage V
if {![string match "*created as 25.0 when left out*" [man create_hello_corner]]} {
    error "create_hello_corner's help doesn't name the temperature default"
}

# Names scoped by an extension class: PARENT/NAME tokens, nesting through
# a parent's own token, and NAME alone within current_hello_scenario.
create_library -name timing_lib
set scenario [create_hello_scenario -library library:timing_lib -name func]
expect "a scenario's token" $scenario hello_scenario:timing_lib/func
set clock [create_hello_clock -scenario $scenario -name CLK]
expect "a clock's token" $clock hello_clock:timing_lib/func/CLK
expect "the token resolves" [dict get [get_properties hello_clock:timing_lib/func/CLK] name] CLK
set other [create_hello_scenario -library library:timing_lib -name test]
create_hello_clock -scenario $other -name CLK
expect "the same name in another scenario" [get_hello_clocks -of $other] hello_clock:timing_lib/test/CLK
expect_error "a bare name with no current scenario" {get_properties hello_clock:CLK} "get_properties: *"
current_hello_scenario $scenario
expect "a bare name in the current scenario" [get_properties hello_clock:CLK .scenario] $scenario
current_hello_scenario $other
expect "the current scenario decides" [get_properties hello_clock:CLK .scenario] $other
expect "get_ defaults to the current scenario" [get_hello_clocks] hello_clock:timing_lib/test/CLK
expect "a full token still resolves" [get_properties hello_clock:timing_lib/func/CLK .scenario] $scenario
expect_error "an unknown parent" {get_properties hello_clock:timing_lib/nope/CLK} "get_properties: *"

# Shared arrays read and set as Tcl lists; report_properties shortens a
# long one.
set table_lib [create_library -name table_lib]
set table [create_hello_table -library $table_lib -name t1 -values {0.5 1.5} -indices {1 2 3}]
expect "a shared array" [get_properties $table .indices] {1 2 3}
set long {}
for {set i 0} {$i < 40} {incr i} {
    lappend long $i
}
update_hello_table $table -indices $long
expect "replaced" [llength [get_properties $table .indices]] 40
expect_error "an index can't be negative" {update_hello_table $table -indices {-1}} "*not an integer from 0*"
rename ::puts ::_hello_real_puts
set ::_hello_report {}
proc ::puts {args} { append ::_hello_report [lindex $args end] "\n" }
report_properties $table
rename ::puts {}
rename ::_hello_real_puts ::puts
if {![regexp {indices:\s+0 1 2 3 4 5 6 7 8 9 \.\.\. \(40 values\)} $::_hello_report]} {
    error "report_properties doesn't shorten a long list: $::_hello_report"
}

# A path through a list gives a value per object reached, a list field a
# list per object; doubles read back exactly.
create_hello_table -library $table_lib -name t2 -values {1.5e-11} -indices {7}
expect "a field through a list hop" [get_properties $table_lib .hello_tables.name] {t1 t2}
expect "a list field per object" [get_properties $table_lib .hello_tables.values] {{0.5 1.5} 1.5e-11}
expect "through nested list hops" [get_properties library:timing_lib .hello_scenarios.clocks.name] {CLK CLK}
expect "in user units through a hop" [get_properties $delay_lib .hello_delays.delay] {0.75 1}
expect "a unit list per object" [close_lists [lindex [get_properties $delay_lib .hello_delays.slews] 1] {0.02 0.1}] 1
expect_error "an unknown field after a hop" {get_properties $table_lib .hello_tables.nope} "*unknown field 'nope' on HelloTable*"
expect_error "one when the hop reaches nothing" {get_properties $delay_lib .hello_tables.nope} "*unknown field 'nope' on HelloTable*"
expect "a list field when the hop reaches nothing" [get_properties $delay_lib .hello_tables.values] {}
set precise [create_hello_result -run $run -slack 1.5e-11 -note met]
expect "a double" [get_properties $precise .slack] 1.5e-11
expect "a double through a hop" [lindex [get_properties $run .results.slack] end] 1.5e-11

# References that keep the occurrence they were named in, and lists of
# references: `mid` is placed twice (u_mid, u_mid2), so its net n_mid has
# two occurrences.
set sv [file tempfile sv_path hello_probe.v]
puts $sv {
module leaf(input a, output y);
  assign y = a;
endmodule
module mid(input a, output y);
  wire n_mid;
  leaf u_leaf(.a(a), .y(n_mid));
  leaf u_out(.a(n_mid), .y(y));
endmodule
module top(input a, output y);
  wire n1;
  mid u_mid(.a(a), .y(n1));
  mid u_mid2(.a(n1), .y(y));
endmodule
}
close $sv
read_verilog -netlist -library probe_lib $sv_path
file delete $sv_path
set probe_lib [get_libraries probe_lib]
current_schematic [get_schematics -of [get_designs -of $probe_lib top]]
set note [create_hello_note -library $probe_lib -body "check the second placement"]
set probe [create_hello_probe -library $probe_lib -name p1 -net net:u_mid2/n_mid \
    -pins {pin:u_mid2/u_leaf/a pin:u_mid/u_out/y} -notes [list $note]]
expect "an occurrence reference" [get_properties $probe .net] net:u_mid2/n_mid
expect "a list of them, in order" [get_properties $probe .pins] {pin:u_mid2/u_leaf/a pin:u_mid/u_out/y}
expect "a plain list" [get_properties $probe .notes] $note
expect "a chained path" [get_properties $probe .notes.body] "check the second placement"
expect "a path through one" [get_properties $probe .net.name] n_mid
expect "filtered through one" [get_hello_probes -of $probe_lib -filter {.net.name == n_mid}] $probe
# Past an occurrence reference, a path names what it reaches in the
# reference's occurrence, not the one it was read from.
expect "its own full name" [get_properties $probe .net.full_name] u_mid2/n_mid
expect "references past a list of them, each in its own" [get_properties $probe .pins.instance] {instance:u_mid2/u_leaf instance:u_mid/u_out}
expect "and past those" [get_properties $probe .pins.net] {net:u_mid2/a net:u_mid/y}
expect "full names past a list of them" [get_properties $probe .pins.full_name] {u_mid2/u_leaf/a u_mid/u_out/y}
expect "full names further on" [get_properties $probe .pins.instance.full_name] {u_mid2/u_leaf u_mid/u_out}
expect "filtered by its full name" [get_hello_probes -of $probe_lib -filter {.net.full_name == u_mid2/n_mid}] $probe
expect "not in the other occurrence" [get_hello_probes -of $probe_lib -filter {.net.full_name =~ u_mid/*}] {}
expect "filtered by full names further on" [get_hello_probes -of $probe_lib -filter {.pins.net.full_name == u_mid/y}] $probe
expect "and negated" [get_hello_probes -of $probe_lib -filter {!.pins.instance.full_name =~ u_mid2/u_out*}] $probe
expect "-of its net, in that occurrence" [get_hello_probes -of net:u_mid2/n_mid] $probe
expect "-of the other occurrence" [get_hello_probes -of net:u_mid/n_mid] {}
expect "-of a listed pin" [get_hello_probes -of pin:u_mid/u_out/y] $probe
expect "-of a listed note" [get_hello_probes -of $note] $probe
expect_error "a token that names nothing" \
    {create_hello_probe -library $probe_lib -name p2 -pins {pin:u_mid2/u_leaf/a pin:u_mid9/u_leaf/a}} "*unknown pin*u_mid9*"

# A computed property that depends on the occurrence: one Pin, a value for
# each place its schematic is instantiated.
expect "in one placement" [get_properties pin:u_mid/u_leaf/a .hello_via] u_mid
expect "in the other" [get_properties pin:u_mid2/u_leaf/a .hello_via] u_mid2
expect "in every property" [dict get [get_properties pin:u_mid2/u_leaf/a] hello_via] u_mid2
expect "none in the current schematic" [get_properties pin:u_mid/a .hello_via] {}
set both {instance:u_mid/u_leaf instance:u_mid2/u_leaf}
expect "filtered on, in each -of's occurrence" [get_pins -of $both a -filter {.hello_via == u_mid2}] pin:u_mid2/u_leaf/a
expect "filtered on across hierarchy" [get_pins -leaf -of net:n1 -filter {.hello_via == u_mid2}] pin:u_mid2/u_leaf/a
expect "past occurrence references" [get_properties $probe .pins.hello_via] {u_mid2 u_mid}
rename ::puts ::_hello_real_puts
set printed {}
proc ::puts {args} { append ::printed [lindex $args end] "\n" }
try {
    report_properties pin:u_mid2/u_leaf/a
} finally {
    rename ::puts {}
    rename ::_hello_real_puts ::puts
}
if {![regexp {hello_via:\s+u_mid2\n} $printed]} {
    error "report_properties doesn't show hello_via: $printed"
}

# Gone when its placement is: an Instance on the path deleted, the probe
# reads unset; undo brings both back.
delete_instance instance:u_mid2
expect "its placement deleted" [get_properties $probe .net] {}
expect "a listed pin's too" [get_properties $probe .pins] pin:u_mid/u_out/y
undo
expect "back with its placement" [get_properties $probe .net] net:u_mid2/n_mid

update_hello_probe $probe -net net:n1 -pins {} -notes {}
expect "one in the current schematic" [get_properties $probe .net] net:n1
expect "a list emptied" [get_properties $probe .pins] {}
update_hello_probe $probe -net {}
expect "cleared" [get_properties $probe .net] {}

# Layout Engine's synthetic Liberty libraries are there for tests.
expect "a library read" [read_liberty [file join $::env(LE_LIBERTY_TEST_DATA_DIR) sta_tt_0p9v_nldm.lib]] liberty_library:sta_tt_0p9v

puts "hello_ext Tcl test passed"

