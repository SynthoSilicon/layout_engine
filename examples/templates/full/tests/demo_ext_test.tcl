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
puts "demo_ext Tcl test passed"
