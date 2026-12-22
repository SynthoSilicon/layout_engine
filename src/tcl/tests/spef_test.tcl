# read_spef and write_spef: into an RC corner, replacing, undo, below an
# instance, writing and reading back, and the errors, over hier_netlist.v.
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl>
#       <path to hier_netlist.v fixture>

if {[llength $argv] != 3} {
    puts stderr "usage: spef_test.tcl <le_tcl.so> <le_tcl_procs.tcl> <hier_netlist.v>"
    exit 2
}
lassign $argv module_path procs_path sv_path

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

proc scratch {text} {
    set channel [file tempfile path le_spef_test.spef]
    puts -nonewline $channel $text
    close $channel
    lappend ::scratch_files $path
    return $path
}

load $module_path le_tcl
source $procs_path

set header "*SPEF \"IEEE 1481-1998\"\n*DESIGN \"top\"\n*C_UNIT 1 FF\n*R_UNIT 1 OHM\n"
set spef [scratch "$header
*D_NET u_mid/y 3
*CONN
*I u_mid/u\\/slash:y O
*I u_mid2/u_leaf:a I
*CAP
1 u_mid/y:1 1
2 u_mid2/u_leaf:a 2
3 u_mid/y:1 u_mid2/n_mid:1 0.5
*RES
1 u_mid/u\\/slash:y u_mid/y:1 10
2 u_mid/y:1 u_mid2/u_leaf:a 20
*END
*D_NET u_mid2/n_mid 1
*CONN
*I u_mid2/u_leaf:y O
*I u_mid2/u/slash:a I
*CAP
1 u_mid2/n_mid:1 1
*RES
1 u_mid2/u_leaf:y u_mid2/n_mid:1 5
2 u_mid2/n_mid:1 u_mid2/u/slash:a 5
*END
"]

check_error "no current schematic" {read_spef $spef} {*no current Schematic*}

check "read_verilog return code" 0 [read_verilog -netlist -library lib $sv_path]
current_schematic [get_schematics -of [get_designs top]]

check "read_spef returns the corner" rc_corner:cworst [read_spef -rc_corner cworst $spef]
check "one object per net" 2 [llength [get_net_parasitics -of rc_corner:cworst]]
set n1 [get_net_parasitics -of net:n1]
check "a net named by a segment is its canonical one" net:n1 [get_properties $n1 .net]
check "source" "spef:$spef" [get_properties $n1 .source]
check "resistances, in kohm" {0.01 0.02} [get_properties $n1 .res_ohms]
check "pins, however their slashes are written" 2 [llength [get_properties [get_net_parasitics -of net:u_mid2/n_mid] .node_pins]]
check "the coupling" [get_net_parasitics -of net:u_mid2/n_mid] [get_properties $n1 .cc_other]

# Again: the same objects, scaled, as one undo step.
check "le_repl_eval" rc_corner:cworst [le_repl_eval [list read_spef -rc_corner rc_corner:cworst -scale_res 2 $spef]]
check "updated in place" $n1 [get_net_parasitics -of net:n1]
check "scaled" {0.02 0.04} [get_properties $n1 .res_ohms]
undo
check "one undo step" {0.01 0.02} [get_properties $n1 .res_ohms]

# There and back.
set written [scratch ""]
check "write_spef" "" [write_spef $written]
read_spef -rc_corner again $written
set again [lsearch -all -inline -not -exact [get_net_parasitics -of net:n1] $n1]
foreach property {.node_names .node_pins .node_pin_index .res_a .res_b .res_ohms .cap_node .cc_node .cc_other_node} {
    check "written and read back: $property" [get_properties $n1 $property] [get_properties $again $property]
}

# Below an instance, by path or token.
set block [scratch "$header
*D_NET n_mid 1
*CONN
*I u_leaf:y O
*CAP
1 n_mid:1 1
*END
"]
foreach path {u_mid instance:u_mid} {
    read_spef -rc_corner block -path $path $block
    set object [get_net_parasitics -of rc_corner:block]
    check "-path $path" net:u_mid/n_mid [get_properties $object .net]
    check "its nodes" {u_mid/u_leaf:y u_mid/n_mid:1} [get_properties $object .node_names]
}

check_error "several corners, none given" {write_spef $written} {write_spef: *several RC corners*}
check_error "no such corner" {write_spef -rc_corner nope $written} {*unknown RC corner 'nope'*}
check_error "missing file" {read_spef $spef.missing} {read_spef: can't read*}
check_error "no such instance" {read_spef -path nope $spef} {read_spef: *nope*}
check_error "an instance with nothing below" {read_spef -path u_leaf $spef} {*no netlist below*}
check_error "syntax" {read_spef -rc_corner bad [scratch "$header*D_NET n1 1\n*CAP\n1 n1:1 n2:1 oops\n*END\n"]} {read_spef: *:7: expected a value, found 'oops'}
check "nothing made on an error" {} [get_rc_corners -filter {.name == bad}]
check_error "scale" {read_spef -scale_cap x $spef} {*-scale_cap must be a number*}
check_error "negative scale" {read_spef -scale_cap -1 $spef} {*can't be negative*}
check_error "two files" {read_spef $spef $spef} {*exactly one <filename>*}

file delete {*}$::scratch_files
puts "spef_test passed"
