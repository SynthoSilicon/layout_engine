# demo_ext's Tcl test (tcl_tests in le_extension.toml), run by `le test`
# through le_shell with every extension loaded. Any error fails it.

proc expect {what actual expected} {
    if {$actual ne $expected} {
        error "$what: expected \"$expected\", got \"$actual\""
    }
}

# A Technology and a current layout to put markers in.
create_technology -database_units_microns 1000
create_library -name lib
create_design -library library:lib -name top
current_layout [create_layout -design design:top]

expect "no markers yet" [demo_marker_count] 0
expect "the new marker's token" [demo_add_marker clock_root -at {1 1} -size 2] demo_marker:clock_root
expect "after adding one" [demo_marker_count] 1
# The class's generated commands work on it too.
expect "found by name" [get_demo_markers -filter {.name == clock_root}] demo_marker:clock_root

# A failing command raises an error and changes nothing.
if {![catch {demo_add_marker clock_root}]} {
    error "a duplicate name should fail"
}
expect "after the failure" [demo_marker_count] 1

# A typed command, or one of these, is one undo step.
expect "cleared" [demo_clear_markers] 1
undo
expect "after undo" [demo_marker_count] 1

# What the mutation listener counts is up to date later in the same line.
expect "a change seen in its own line" [le_repl_eval {
    set before [get_properties [get_layouts] .demo_marker_changes]
    demo_add_marker same_line -at {2 2} -size 2
    set after [get_properties [get_layouts] .demo_marker_changes]
    expr {$after - $before}
}] 1
undo

# Help is registered like a core command's.
if {![string match "*-size*" [man demo_add_marker]]} {
    error "demo_add_marker has no help"
}
expect "the raw command" [demo_ext_version] "demo_ext 0.1.0"
expect "the resource" [demo_about] "demo_ext: markers in a layout."
# The mode demo_ext registered: set_mode switches to it by name.
set_mode demo_place
expect "the extension's mode" [get_mode] demo_place
set_mode select
# demo_ext's computed property, read and filtered on like a stored one.
set top [create_design -library [create_library -name pin_count_lib] -name top]
set schematic [create_schematic -design $top]
# An instance's token names it within the current schematic.
current_schematic $schematic
set big [create_instance -schematic $schematic -name big]
set small [create_instance -schematic $schematic -name small]
foreach pin {A B C} {
    create_pin -instance $big -name $pin
}
create_pin -instance $small -name A
expect "the computed property" [get_properties $big .demo_pin_count] 3
expect "in every property" [dict get [get_properties $small] demo_pin_count] 1
expect "a filter on it" [get_instances -of $schematic -filter {.demo_pin_count > 2}] $big
# report_properties prints: catch what it puts.
proc capture_output {script} {
    rename ::puts ::_demo_real_puts
    set ::_demo_output {}
    proc ::puts {args} { append ::_demo_output [lindex $args end] "\n" }
    try {
        uplevel 1 $script
    } finally {
        rename ::puts {}
        rename ::_demo_real_puts ::puts
    }
    return $::_demo_output
}
if {![regexp {demo_pin_count:\s+3\n} [capture_output {report_properties $big}]]} {
    error "report_properties doesn't show demo_pin_count"
}
puts "demo_ext Tcl test passed"
