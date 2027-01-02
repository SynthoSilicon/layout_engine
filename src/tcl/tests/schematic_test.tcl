# The schematic view's commands: what each shows, what it refuses, and the
# picture.
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl>
#       <path to clock_tree.lef> <path to clock_tree.v>

if {[llength $argv] != 4} {
    puts stderr "usage: schematic_test.tcl <le_tcl.so> <le_tcl_procs.tcl> <clock_tree.lef> <clock_tree.v>"
    exit 2
}
lassign $argv module_path procs_path lef_path verilog_path

proc check {what expected actual} {
    if {$expected ne $actual} {
        puts stderr "FAIL: $what - expected {$expected}, got {$actual}"
        exit 1
    }
    puts "ok: $what = {$actual}"
}

proc check_error {what script pattern} {
    if {![catch {uplevel 1 $script} message]} {
        puts stderr "FAIL: $what - expected an error, got {$message}"
        exit 1
    }
    if {![string match $pattern $message]} {
        puts stderr "FAIL: $what - error {$message} doesn't match {$pattern}"
        exit 1
    }
    puts "ok: $what errors"
}

proc picture {} {
    close [file tempfile path .svg]
    schematic_write_svg $path
    set file [open $path]
    set text [read $file]
    close $file
    file delete $path
    return $text
}

load $module_path le_tcl
source $procs_path

check_error "no design" {schematic_show -all} "*no current schematic*"
check "nothing shown" {} [schematic_objects]
check_error "a picture of nothing" {schematic_write_svg /nowhere/x.svg} "*shows nothing*"

read_lef -library cells $lef_path
read_verilog -netlist -library lib $verilog_path
set top [get_schematics -of [get_designs top]]
set block [get_schematics -of [get_designs block]]
current_schematic $top

schematic_show -all
check "all, with the block closed" \
    {instance:b instance:g instance:r0 instance:r1 instance:r2 instance:u port:clk port:d port:en port:q} [schematic_objects]
schematic_hide {instance:b instance:g port:en port:d}
check "some hidden" {instance:r0 instance:r1 instance:r2 instance:u port:clk port:q} [schematic_objects]
schematic_show instance:u/r1
check "inside a block" {instance:u instance:u/r1} [schematic_objects]
schematic_show {pin:b/A port:q} -add
check "added" {instance:b instance:u instance:u/r1 port:q} [schematic_objects]
schematic_show net:n0
check "a net" {instance:r0 instance:r1} [schematic_objects]
schematic_show {} -add
check "nothing added" {instance:r0 instance:r1} [schematic_objects]

check_error "neither objects nor -all" {schematic_show} "*expected one list*"
check_error "both" {schematic_show instance:b -all} "*expected one list*"
check_error "an unknown object" {schematic_show {instance:b instance:nope}} "schematic_show: *nope*"
check_error "a port below" {schematic_show port:u/ck} "*port:u/ck*is not*"
check_error "a design" {schematic_show design:block} "*design:block*is not*"
check "kept after errors" {instance:r0 instance:r1} [schematic_objects]

schematic_show_path {pin:r2/CK pin:r2/Q pin:u/r0/D}
check "a path into a block" {instance:r2 instance:u instance:u/r0} [schematic_objects]
check "its two wires are red" 1 [expr {[regexp -all {stroke="#d0021b"} [picture]] >= 2}]
schematic_show_path {port:d pin:r0/D}
check "a path from a port" {instance:r0 port:d} [schematic_objects]
check_error "an instance on a path" {schematic_show_path instance:r0} "*instance:r0*is not*"
check_error "no path" {schematic_show_path} "*expected one list*"

schematic_show_clock port:clk
check "a clock up to its gate" {instance:b instance:g instance:r0 instance:r1 instance:r2 port:clk} [schematic_objects]
check "the registers in one symbol" 1 [string match "*>3 DFF<*" [picture]]
schematic_show_clock net:c -through design:GATE -each
check "and through it" {instance:b instance:g instance:r0 instance:r1 instance:r2 instance:u instance:u/b instance:u/r0 instance:u/r1 port:clk} \
    [lsort [concat [schematic_objects] port:clk]]
check "each on its own" 0 [string match "*DFF<*3 DFF<*" [picture]]
check_error "no source" {schematic_show_clock {}} "*expected the clock's source*"
check_error "a source off any net" {schematic_show_clock instance:b} "*is not a net*"
check_error "an unknown gate" {schematic_show_clock port:clk -through design:nope} "*unknown design*nope*"

# Blocks in place, and what they showed kept while they are closed.
schematic_show {instance:u instance:b}
schematic_open instance:u
check "opened" {instance:b instance:u instance:u/b instance:u/r0 instance:u/r1} [schematic_objects]
schematic_hide instance:u/b
schematic_close instance:u
check "closed" {instance:b instance:u} [schematic_objects]
schematic_open instance:u
check "opened as it was" {instance:b instance:u instance:u/r0 instance:u/r1} [schematic_objects]
check_error "a cell opened" {schematic_open instance:b} "schematic_open: *instance:b*is not an instance with*"
check_error "a net closed" {schematic_close net:c} "schematic_close: *net:c*is not*"
check_error "no block" {schematic_open} "*expected one list*"

# Selected as layout objects are, by the name of their place in the hierarchy.
select {instance:u/r0 net:c pin:r0/D port:clk}
select net:c
check "selected" {instance:u/r0 net:c pin:r0/D port:clk} [get_selection]
check "nothing of it to delete" 0 [delete_selected_pieces]
# In another schematic those names are of other objects, or of none.
open_design block -view schematic
check "another schematic's not named" {} [get_selection]
current_schematic $top
check "named again" {instance:u/r0 net:c pin:r0/D port:clk} [get_selection]
check_error "an unknown net" {select net:nope} "*nope*"
deselect_all
check "none" {} [get_selection]

check "names shown" true [schematic_visible pins]
check "net names not" false [schematic_visible net_names]
schematic_visible net_names true
check "until asked for" true [schematic_visible net_names]
schematic_visible net_names no
schematic_selectable nets false
check "nets not selected" false [schematic_selectable nets]
schematic_selectable nets true
check_error "an unknown row" {schematic_visible gates} "*unknown row*gates*"
check_error "a row without objects" {schematic_selectable net_names} "*unknown row*"
check_error "not a boolean" {schematic_visible nets maybe} "*expected true or false*"
check_error "no row" {schematic_visible} "*expected a row*"

current_schematic $block
check "opens a design" design:top [open_design top -view schematic]
check "makes it current" $top [current_schematic]
check "and shows it all" 10 [llength [schematic_objects]]
check_error "one without a netlist" {open_design DFF -view schematic} "*no Instances*"
check_error "an unknown view" {open_design top -view netlist} "*not supported*"

# Another schematic made current: the view stays, adding to it is refused.
current_schematic $block
check "of another schematic" {} [schematic_objects]
check_error "added to another" {schematic_show instance:b -add} "*another schematic*"
schematic_show instance:b
check "a new view" instance:b [schematic_objects]

# A deleted object is gone from the view, and back when that is undone.
current_schematic $top
schematic_show {instance:r0 instance:r1}
select {instance:r0 pin:r0/D instance:r1}
le_repl_eval {delete_instance instance:r0}
check "one deleted" instance:r1 [schematic_objects]
check "and not in the selection" {instance:r1} [get_selection]
undo
check "and undone" {instance:r0 instance:r1} [schematic_objects]
check "selected again" {instance:r0 pin:r0/D instance:r1} [get_selection]
deselect_all

check_error "cells not known" {schematic_collapse} "schematic_collapse: *read_liberty*"
schematic_collapse buses
check_error "registers not known" {schematic_show_fanin instance:r1 -levels all} "schematic_show_fanin: which cells are registers*"
# Cells drawn from their functions, and a clock that goes on through the gates
# known to be some.
schematic_show_clock port:clk
check "the clock stops at an unknown gate" 0 [expr {"instance:u/b" in [schematic_objects]}]
set boxes [picture]
set lib_path [file join [file dirname $lef_path] clock_tree.lib]
check_error "no file" {read_liberty {}} "*expected one or more*"
check_error "an unknown file" [list read_liberty -symbols [list $lib_path /nowhere/x.lib]] "read_liberty: */nowhere/x.lib*"
check "nothing read after an error" 1 [expr {[picture] eq $boxes}]
read_liberty -symbols [list $lib_path]
check "gates drawn" 1 [regexp {<circle|Z" fill="#fdf6e3"} [picture]]
schematic_show_clock port:clk
check "the clock goes on" 1 [expr {"instance:u/b" in [schematic_objects]}]

# What drives an object, and what it drives.
schematic_show_fanin pin:r1/D
check "one level" {instance:r0 instance:r1} [schematic_objects]
schematic_show_fanout port:clk -levels all
check "up to registers and gates" {instance:b instance:g instance:r0 instance:r1 instance:r2 port:clk} [schematic_objects]
schematic_show_fanin instance:r0 -add -levels 1
check "added" 1 [expr {"port:d" in [schematic_objects]}]
schematic_show_fanout pin:r2/Q -levels all
check "into a block" 1 [expr {"instance:u/r0" in [schematic_objects]}]
schematic_show_fanin instance:u
check "of a block" {instance:g instance:r2 instance:u} [schematic_objects]
set kept [schematic_objects]
check_error "no levels" {schematic_show_fanout net:c -levels 0} "schematic_show_fanout: *-levels*"
check_error "nothing to start from" {schematic_show_fanout {}} "*expected one list*"
check_error "a design to start from" {schematic_show_fanout design:top} "*design:top*is not*"
check "kept after errors" $kept [schematic_objects]

# Several as one, and each again.
set file [file tempfile path .v]
puts $file {module bits(input ck, input [1:0] d, output [1:0] q, output z);
  wire n;
  DFF d_reg_0_(.D(d[0]), .CK(ck), .Q(q[0]));
  DFF \d_reg[1] (.D(d[1]), .CK(ck), .Q(q[1]));
  BUF b0(.A(d[0]), .Z(n));
  BUF b1(.A(n), .Z(z));
endmodule}
close $file
read_verilog -netlist -library lib $path
file delete $path
current_schematic [get_schematics -of [get_designs bits]]
schematic_show -all
proc symbols {} {
    set text [picture]
    return [list [string match "*>2 DFF<*" $text] [string match "*>2 BUF<*" $text] [string match "*>/2<*" $text]]
}
set shown [schematic_objects]
check "each on its own" {0 0 0} [symbols]
schematic_collapse
check "all collapsed" {1 1 1} [symbols]
check "the same is shown" $shown [schematic_objects]
schematic_expand instance:b1
check "one apart" {1 0 1} [symbols]
schematic_expand
check "all apart" {0 0 0} [symbols]
schematic_collapse registers
check "registers, with a bus pin" {1 0 1} [symbols]
schematic_collapse {buffers buses}
check "and the rest" {1 1 1} [symbols]
# The registers again, now with their clocks on two nets.
update_pin {pin:d_reg[1]/CK} -net net:n
proc split_symbols {nets} {
    schematic_expand
    set_schematic_register_split $nets
    schematic_collapse registers
    return [list [get_schematic_register_split] [lindex [symbols] 0]]
}
check "any clock" {{} 1} [split_symbols {}]
check "a clock each" {clock 0} [split_symbols clock]
check "set and reset" {{set reset} 1} [split_symbols {reset set}]
check_error "an unknown net" {set_schematic_register_split {clock data}} "set_schematic_register_split: *data*"
check_error "no list" {set_schematic_register_split} "*expected one list*"
check "kept" {set reset} [get_schematic_register_split]
set_schematic_register_split {}
undo
schematic_expand
schematic_collapse
check_error "an unknown kind" {schematic_collapse {buses gates}} "schematic_collapse: *gates*"
check_error "no kind" {schematic_collapse {}} "*expected one list*"
check_error "a net" {schematic_expand net:n} "schematic_expand: *net:n*is not*"
check_error "no instance" {schematic_expand {}} "*expected one list*"
check "kept after errors" {1 1 1} [symbols]

# A clock tree of three buffers, and its two registers on a net each.
set file [file tempfile path .v]
puts $file {module clock_fork(input ck, d);
  wire n, a, b, x, y;
  BUF b0(.A(ck), .Z(n));
  BUF b1(.A(n), .Z(a));
  BUF b2(.A(n), .Z(b));
  DFF r0(.D(d), .CK(a), .Q(x));
  DFF r1(.D(d), .CK(b), .Q(y));
endmodule}
close $file
read_verilog -netlist -library lib $path
file delete $path
current_schematic [get_schematics -of [get_designs clock_fork]]
schematic_show_clock port:ck
proc tree_texts {} {
    set text [picture]
    return [list [string match "*>3 buffers, 2 levels<*" $text] [string match "*>2 DFF<*" $text] [string match "*>2 nets<*" $text]]
}
schematic_collapse
check "no tree unless asked for" {0 0 0} [tree_texts]
schematic_collapse trees
check "a tree" {1 1 1} [tree_texts]
schematic_expand instance:b1
check "the tree apart" {0 1} [lrange [tree_texts] 0 1]
schematic_collapse {trees registers}
check "a tree again" 1 [lindex [tree_texts] 0]

check_error "a file that can't be written" {schematic_write_svg /nowhere/x.svg} "*can't write*"
puts "all schematic view checks passed"
