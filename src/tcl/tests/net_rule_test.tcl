# A net's non-default rule and shield nets: update_net/create_net
# -non_default_rule and -shield_nets, with rules defined by commands and no LEF read, and through write_def/read_def.
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl>
#   or: load <le_tcl module> <le_tcl_procs.tcl> <.def file>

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

if {[lindex $argv 0] eq "load"} {
    lassign $argv - module_path procs_path def_path
    load $module_path le_tcl
    source $procs_path
    # The DEF alone defines the rule and says which nets use it.
    check "read_def return code" 0 [read_def -library lib $def_path]
    set layout [get_layouts -of [get_designs top]]
    current_layout $layout
    set route [get_routes -of $layout clk]
    check "the route has the rule" non_default_rule:CLK_2W2S [get_properties $route .non_default_rule]
    set rule_layer [get_non_default_rule_layers -of non_default_rule:CLK_2W2S]
    check "its width" 0.140 [get_properties $rule_layer .width]
    check "its spacing" 0.150 [get_properties $rule_layer .spacing]
    # Linked to a netlist, the net has it.
    current_schematic [create_schematic -design [get_designs top]]
    create_net -name clk
    link
    check "the net takes the rule" non_default_rule:CLK_2W2S [get_properties net:clk .non_default_rule]
    check "and the shield nets" {VDD VSS} [get_properties net:clk .shield_nets]
    exit 0
}

if {[llength $argv] != 2} {
    puts stderr "usage: net_rule_test.tcl <le_tcl.so> <le_tcl_procs.tcl>"
    exit 2
}
lassign $argv module_path procs_path
load $module_path le_tcl
source $procs_path

set tech [create_technology -database_units_microns 1000]
create_layer -technology $tech -name M3 -type ROUTING -direction H -width 0.07
set rule [create_non_default_rule -technology $tech -name CLK_2W2S]
check "the rule's token" non_default_rule:CLK_2W2S $rule
create_non_default_rule_layer -non_default_rule $rule -layer_name M3 -width 0.14 -spacing 0.15

set design [create_design -library [create_library -name lib] -name top]
set layout [create_layout -design $design]
current_schematic [create_schematic -design $design]
create_net -name clk
create_net -name wide -non_default_rule $rule
create_net -name plain
check "create_net sets it" $rule [get_properties net:wide .non_default_rule]
check "unset by default" {} [get_properties net:clk .non_default_rule]

le_repl_eval "update_net net:clk -non_default_rule $rule"
check "update_net sets it" $rule [get_properties net:clk .non_default_rule]
undo
check "undo" {} [get_properties net:clk .non_default_rule]
redo
check "redo" $rule [get_properties net:clk .non_default_rule]
update_net net:clk -use CLOCK
check "another change keeps it" $rule [get_properties net:clk .non_default_rule]
update_net net:clk -name clk2
check "so does a rename" $rule [get_properties net:clk2 .non_default_rule]
update_net net:clk2 -name clk
check "filter by rule" {net:clk net:wide} [lsort [get_nets -filter {.non_default_rule.name == CLK_2W2S}]]
check_error "an unknown rule" {update_net net:clk -non_default_rule non_default_rule:NOPE} "*unknown non_default_rule*"
check_error "a layer" {update_net net:clk -non_default_rule layer:M3} "*unknown non_default_rule*"
check "a failed update changes nothing" $rule [get_properties net:clk .non_default_rule]
update_net net:wide -non_default_rule {}
check "an empty value clears it" {} [get_properties net:wide .non_default_rule]
update_net net:clk -shield_nets {VSS VDD}
check "shield nets" {VSS VDD} [get_properties net:clk .shield_nets]
check "the rule is kept" $rule [get_properties net:clk .non_default_rule]
update_net net:clk -use CLOCK
check "another change keeps them" {VSS VDD} [get_properties net:clk .shield_nets]
create_net -name s -shield_nets VSS
check "create_net sets them" VSS [get_properties net:s .shield_nets]
update_net net:s -shield_nets {}
check "an empty value clears them" {} [get_properties net:s .shield_nets]
check_error "a net shielding itself" {update_net net:s -shield_nets s} "*can't shield itself*"
check_error "the same shield twice" {update_net net:s -shield_nets {VSS VSS}} "*given twice*"
check "help lists it" 1 [string match "*-non_default_rule*" [update_net -help]]

# [pid]: tests run in parallel, and other build trees may run this one too.
set def_path [file join [expr {[info exists ::env(TMPDIR)] ? $::env(TMPDIR) : "/tmp"}] net_rule_test_[pid].def]
write_def -layout $layout $def_path
set failed [catch {exec [info nameofexecutable] [info script] load $module_path $procs_path $def_path 2>@1} output]
file delete $def_path
puts $output
if {$failed} {
    exit 1
}

puts "PASS"
