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

# Another schematic made current: the view stays, adding to it is refused.
current_schematic $block
check "of another schematic" {} [schematic_objects]
check_error "added to another" {schematic_show instance:b -add} "*another schematic*"
schematic_show instance:b
check "a new view" instance:b [schematic_objects]

# A deleted object is gone from the view, and back when that is undone.
current_schematic $top
schematic_show {instance:r0 instance:r1}
le_repl_eval {delete_instance instance:r0}
check "one deleted" instance:r1 [schematic_objects]
undo
check "and undone" {instance:r0 instance:r1} [schematic_objects]

check_error "a file that can't be written" {schematic_write_svg /nowhere/x.svg} "*can't write*"
puts "all schematic view checks passed"
