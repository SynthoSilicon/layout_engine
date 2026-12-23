# Connectivity across hierarchy: get_pins -leaf, get_nets -connected and a
# net's .canonical_net/.segments, over hier_netlist.v, where top's n1 joins
# u_mid's y and u_mid2's a.
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl>
#       <path to hier_netlist.v fixture>

if {[llength $argv] != 3} {
    puts stderr "usage: connectivity_test.tcl <le_tcl.so> <le_tcl_procs.tcl> <hier_netlist.v>"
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

load $module_path le_tcl
source $procs_path

check "read_verilog return code" 0 [read_verilog -netlist -library lib $sv_path]
set top [get_schematics -of [get_designs top]]
set mid [get_schematics -of [get_designs mid]]
current_schematic $top

set n1_pins [lsort [list {pin:u_mid/u\/slash/y} pin:u_mid2/u_leaf/a]]
check "leaf pins of a top net" $n1_pins [get_pins -leaf -of net:n1]
check "the same from a segment below" $n1_pins [get_pins -leaf -of net:u_mid2/a]
check "and from the other one" $n1_pins [get_pins -leaf -of net:u_mid/y]
check "a name narrows them" pin:u_mid2/u_leaf/a [get_pins -leaf -of net:n1 a]
check "so does -filter" [list {pin:u_mid/u\/slash/y}] [get_pins -leaf -of net:n1 -filter {.full_name =~ u_mid/*}]
check "a top port's net" pin:u_mid/u_leaf/a [get_pins -leaf -of net:a]
check "several nets" [lsort [concat $n1_pins pin:u_mid/u_leaf/a]] [get_pins -leaf -of {net:n1 net:a}]
check "a net within one placement" [lsort [list pin:u_mid2/u_leaf/y {pin:u_mid2/u\/slash/a}]] [get_pins -leaf -of net:u_mid2/n_mid]
check "-of an instance still works" [list pin:u_mid/a pin:u_mid/y] [get_pins -of instance:u_mid]

set n1_segments [list net:n1 net:u_mid/y net:u_mid2/a]
check "every segment" $n1_segments [get_nets -connected -of net:u_mid2/a]
check "a name narrows them" net:u_mid2/a [get_nets -connected -of net:n1 a]
check "a net alone is its own segment" net:u_mid2/n_mid [get_nets -connected -of net:u_mid2/n_mid]

check "canonical net" net:n1 [get_properties net:u_mid2/a .canonical_net]
check "of the canonical segment itself" net:n1 [get_properties net:n1 .canonical_net]
check "segments, canonical first" $n1_segments [get_properties net:u_mid/y .segments]
check "in the property table" net:n1 [dict get [get_properties net:u_mid/y] canonical_net]
check "filter on it" $n1_segments [get_nets ** -filter {.canonical_net == net:n1}]
check "a top-level filter" [list net:n1] [get_nets -filter {.canonical_net == net:n1}]

check_error "-leaf needs -of" {get_pins -leaf} "*-leaf needs -of*"
check_error "-leaf of no nets" {get_pins -leaf -of [get_nets nope]} "get_pins: the -of list is empty*"
check_error "-connected of no nets" {get_nets -connected -of [get_nets nope]} "get_nets: the -of list is empty*"
check_error "-leaf takes nets" {get_pins -leaf -of instance:u_mid} "*-of only accepts net:*"
check_error "-connected takes nets" {get_nets -connected -of $top} "*-of only accepts net:*"
check_error "an unknown net" {get_pins -leaf -of net:nope} "*unknown net*"
check_error "an unknown flag" {get_pins -bogus} "*unknown flag -bogus*"

# Occurrences are walks from the current schematic, whatever it is.
current_schematic $mid
check "from mid" [lsort [concat [get_pins -of instance:u_leaf y] [get_pins -of {instance:u\/slash} a]]] [get_pins -leaf -of net:n_mid]
check "mid's port net" net:y [get_properties net:y .canonical_net]

# The snapshot follows edits.
current_schematic $top
create_pin -instance instance:u_leaf -name extra -net net:n1
check "a new leaf pin on the net" [lsort [concat $n1_pins pin:u_leaf/extra]] [get_pins -leaf -of net:n1]

# A net joined to another, as Verilog's assign does, is one with it.
create_net -schematic $top -name joined_a
create_net -schematic $top -name joined_b
update_net net:joined_b -joined_to net:joined_a
check "joined_to reads back" net:joined_a [get_properties net:joined_b .joined_to]
check "one net" {net:joined_a net:joined_b} [lsort [get_nets -connected -of net:joined_b]]
check "named by the first" net:joined_a [get_properties net:joined_b .canonical_net]
update_net net:joined_b -use SIGNAL
check "another change keeps it joined" net:joined_a [get_properties net:joined_b .joined_to]
check_error "an unknown net to join" {update_net net:joined_b -joined_to net:nope} "*unknown net*"
check_error "a net to itself" {update_net net:joined_b -joined_to net:joined_b} "*can't be joined to itself*"
update_net net:joined_b -joined_to {}
check "parted" net:joined_b [get_nets -connected -of net:joined_b]
update_net net:joined_b -joined_to net:joined_a
delete_net net:joined_a
check "the net joined to is gone" {} [get_properties net:joined_b .joined_to]

puts "PASS"
