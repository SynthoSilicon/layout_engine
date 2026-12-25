# Tokens for objects below the current schematic carry the instance path
# they were reached by and resolve back to the same object; a token that
# names nothing makes get_properties/report_properties fail.
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl>
#       <path to hier_netlist.v fixture>

if {[llength $argv] != 3} {
    puts stderr "usage: hier_token_test.tcl <le_tcl.so> <le_tcl_procs.tcl> <hier_netlist.v>"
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

set nested [get_instances u_mid/u_leaf]
check "nested instance token" instance:u_mid/u_leaf $nested
check "nested .name" u_leaf [get_properties $nested .name]
check "nested .reference_name" leaf [get_properties $nested .reference_name]
check "nested pins" 2 [llength [get_pins -of $nested]]

# mid has one Schematic however often it's placed, but a path names one
# placement: the token keeps the path it was reached by.
check "second placement's path" instance:u_mid2/u_leaf [get_instances u_mid2/u_leaf]
check "both placements" [list instance:u_mid/u_leaf instance:u_mid2/u_leaf] [get_instances u_mid*/u_leaf]

check "top-level same-named instance" instance:u_leaf [get_instances u_leaf]
check "top-level .reference_name" leaf [get_properties instance:u_leaf .reference_name]

check "recursive search, once per occurrence" \
    [list instance:u_leaf instance:u_mid {instance:u_mid/u\/slash} instance:u_mid/u_leaf \
         instance:u_mid2 {instance:u_mid2/u\/slash} instance:u_mid2/u_leaf] \
    [get_instances **]
check "escaped name resolves" u/slash [get_properties {instance:u_mid/u\/slash} .name]

check "nested net" net:u_mid/n_mid [get_nets u_mid/n_mid]
check "nested net .name" n_mid [get_properties net:u_mid/n_mid .name]
check "nested port" port:u_mid/a [get_ports u_mid/a]
check "nested port .name" a [get_properties port:u_mid/a .name]
check "a net in the second placement" net:u_mid2/n_mid [get_nets u_mid2/n_mid]
check "a port in the second placement" port:u_mid2/a [get_ports u_mid2/a]
check "every placement's n_mid" [list net:u_mid/n_mid net:u_mid2/n_mid] [get_nets **/n_mid]

check "-of a schematic below the current one" \
    [list {instance:u_mid/u\/slash} instance:u_mid/u_leaf] [get_instances -of $mid]

# Tokens are relative to the current schematic.
current_schematic $mid
check "a slash in a name is escaped" [list {instance:u\/slash}] [get_instances *slash]
foreach token {{instance:u/slash} {instance:u\/slash}} {
    check "$token .name" u/slash [get_properties $token .name]
    check "-of $token" [list {pin:u\/slash/a} {pin:u\/slash/y}] [get_pins -of $token]
    check "-of a list holding $token" [list {pin:u\/slash/a} {pin:u\/slash/y}] [get_pins -of [list $token]]
}
check "an escaped pin path" a [get_properties {pin:u\/slash/a} .name]
check "its .full_name" {u\/slash/a} [get_properties {pin:u\/slash/a} .full_name]
check "typed without the escape" a [get_properties pin:u/slash/a .name]
check_error "an escaped name of nothing" {get_pins -of {instance:u\/nope}} {*names no object*}
check "token within the current schematic" instance:u_leaf [get_instances u_leaf]
check "nested token after current_schematic" leaf \
    [get_properties instance:u_leaf .reference_name]

current_schematic $top
check_error "unknown instance" {get_properties instance:nope .name} \
    {get_properties: "instance:nope" names no object*}
check_error "unknown nested instance" {get_properties instance:u_mid/nope .name} \
    {get_properties: "instance:u_mid/nope" names no object*}
check_error "unknown net, all properties" {get_properties net:nope} \
    {get_properties: "net:nope" names no object*}
check_error "report_properties" {report_properties instance:nope} \
    {report_properties: "instance:nope" names no object*}

# An -of token that names nothing is an error, not a search of the default
# scope, whether the name search, the path search or a list reaches it.
check_error "-of an unknown instance" {get_pins -of instance:nope} \
    {get_pins: "instance:nope" names no object*}
check_error "-of an unknown nested instance" {get_pins -of instance:u_mid/nope} \
    {get_pins: "instance:u_mid/nope" names no object*}
check_error "-of a list with an unknown instance" {get_pins -of {instance:u_leaf instance:nope}} \
    {get_pins: "instance:nope" names no object*}
foreach command {get_instances get_nets get_ports} {
    foreach name {* ** u_mid/*} {
        check_error "$command $name -of an unknown schematic" {$command $name -of schematic:999} \
            "$command: \"schematic:999\" names no object*"
    }
}

# So is an empty -of list, for the path searches too.
foreach command {get_instances get_nets get_ports} {
    foreach name {* ** u_mid/*} {
        check_error "$command $name -of an empty list" {$command $name -of {}} "$command: the -of list is empty*"
    }
}
check_error "pins of no instances" {get_pins -of [get_instances nope]} "get_pins: the -of list is empty*"

# A token with an escaped name works bare and as a list element.
set escaped {instance:u_mid/u\/slash}
set escaped_pins [list {pin:u_mid/u\/slash/a} {pin:u_mid/u\/slash/y}]
check "-of an escaped name" $escaped_pins [get_pins -of $escaped]
check "-of a list holding one" $escaped_pins [get_pins -of [list $escaped]]
check "-of a token with whitespace after it" 2 [llength [get_pins -of "instance:u_leaf \n"]]

# A reference reads back as its object's own token, the one get_<type>s
# returns, named from the current schematic, so it resolves.
current_schematic $top
set nested_y [get_pins -of $nested -filter {.name == y}]
check "a nested pin's net is its get_nets token" net:u_mid/n_mid [get_properties $nested_y .net]
check "the net token resolves" n_mid [get_properties [get_properties $nested_y .net] .name]
check "the whole table agrees" net:u_mid/n_mid [dict get [get_properties $nested_y] net]

# A Pin is named under its Instance, so it carries the occurrence too,
# and what it references is named in that occurrence.
set second [get_instances u_mid2/u_leaf]
check "pins of the second placement" [list pin:u_mid2/u_leaf/a pin:u_mid2/u_leaf/y] [get_pins -of $second]
check "a pin token resolves" y [get_properties pin:u_mid2/u_leaf/y .name]
check "its net in the same occurrence" net:u_mid2/n_mid [get_properties pin:u_mid2/u_leaf/y .net]
check "the whole table agrees" net:u_mid2/n_mid [dict get [get_properties pin:u_mid2/u_leaf/y] net]
check "its instance in the same occurrence" instance:u_mid2/u_leaf [get_properties pin:u_mid2/u_leaf/y .instance]
check "the first placement's pin" net:u_mid/n_mid [get_properties pin:u_mid/u_leaf/y .net]
check "a top-level pin" net:n1 [get_properties pin:u_mid2/a .net]
check_error "a pin of no such instance" {get_properties pin:u_mid3/u_leaf/y .name} \
    {get_properties: "pin:u_mid3/u_leaf/y" names no object*}

# full_name: the object's name in the occurrence its token names.
check "an instance's full_name" u_mid2/u_leaf [get_properties instance:u_mid2/u_leaf .full_name]
check "a pin's full_name" u_mid2/u_leaf/y [get_properties pin:u_mid2/u_leaf/y .full_name]
check "a net's full_name" u_mid2/n_mid [get_properties net:u_mid2/n_mid .full_name]
check "a top-level net's full_name" n1 [get_properties net:n1 .full_name]
check "full_name in the table" u_mid2/u_leaf/y [dict get [get_properties pin:u_mid2/u_leaf/y] full_name]
check "an escaped name" {u_mid2/u\/slash} [get_properties {instance:u_mid2/u\/slash} .full_name]

# -filter on .full_name: each candidate's name in the occurrence it was
# reached in, as SDC's get_cells -filter {full_name =~ ...} expects.
check "filter every occurrence by full_name" [list instance:u_mid/u_leaf instance:u_mid2/u_leaf] \
    [get_instances ** -filter {.full_name =~ */u_leaf}]
check "one placement's instances" [list {instance:u_mid2/u\/slash} instance:u_mid2/u_leaf] \
    [get_instances ** -filter {.full_name =~ u_mid2/*}]
check "a flat search's full_name is the name" instance:u_leaf [get_instances -filter {.full_name == u_leaf}]
check "-of names candidates in its occurrence" pin:u_mid2/u_leaf/y \
    [get_pins -of $second -filter {.full_name == u_mid2/u_leaf/y}]
check "combined with a field" net:u_mid2/n_mid [get_nets ** -filter {.full_name =~ u_mid2/* && .name == n_mid}]
check_error "only netlist objects have one" {get_libraries -filter {.full_name == lib}} "*full_name*"

# A Design name in two Libraries: the token names its Library.
create_design -library [create_library -name other_lib] -name leaf
set leaf_ref [get_properties instance:u_leaf .reference_design]
check "an ambiguous design's token" design:lib/leaf $leaf_ref
check "it is get_designs' token" 1 [expr {$leaf_ref in [get_designs]}]
check "it resolves" lib [get_properties $leaf_ref .library.name]

# Parasitics: a net placement's RC network at a corner, its resistances
# and capacitances in the session's units (kohm, pF).
set corner [create_rc_corner -name cworst -temperature 125]
check "a corner's token" rc_corner:cworst $corner
set rc [create_net_parasitics -rc_corner $corner -net net:u_mid2/n_mid -source spef:top.spef \
    -node_count 2 -node_pins {pin:u_mid2/u_leaf/y} -node_pin_index {0} \
    -res_a {0} -res_b {1} -res_ohms {0.012} -cap_node {1} -cap_farads {0.002}]
check "its net, in that placement" net:u_mid2/n_mid [get_properties $rc .net]
check "its pins" pin:u_mid2/u_leaf/y [get_properties $rc .node_pins]
check "resistances in kohm" 0.012 [get_properties $rc .res_ohms]
check "found from its net placement" $rc [get_net_parasitics -of net:u_mid2/n_mid]
check "not from the other placement" {} [get_net_parasitics -of net:u_mid/n_mid]
check "found from its corner" $rc [get_net_parasitics -of $corner]

# A coupling to neighbours that aren't known has no other net, and one whose
# net's RC is deleted reads the same: the lists stay in step.
set other [create_net_parasitics -rc_corner $corner -net net:u_mid/n_mid -source test -node_count 1]
set coupled [create_net_parasitics -rc_corner $corner -net net:n1 -source test -node_count 2 \
    -cc_node {0 1 1} -cc_other [list {} $other {}] -cc_other_node {0 0 0} -cc_farads {0.001 0.002 0.003}]
check "unknown neighbours" [list {} $other {}] [get_properties $coupled .cc_other]
check "found from a known one" $coupled [get_net_parasitics -of $other]
update_net_parasitics $coupled -cc_other [list $other {} {}]
check "changed" [list $other {} {}] [get_properties $coupled .cc_other]
undo
check "undone" [list {} $other {}] [get_properties $coupled .cc_other]
delete_net_parasitics $other
check "a deleted neighbour" {{} {} {}} [get_properties $coupled .cc_other]
check_error "a token that names nothing" {update_net_parasitics $coupled -cc_other {{} net_parasitics:99 {}}} "*unknown net_parasitics \"net_parasitics:99\"*"
check_error "an unset pin" {update_net_parasitics $coupled -node_pins {{}}} "*unknown pin*"

puts "PASS"
