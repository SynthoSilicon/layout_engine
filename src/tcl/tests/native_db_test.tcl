# Regression check for the native database file commands (write_db/read_db/
# db_info) through the real TCL layer.
# read_db only loads into an empty session, so the load half runs in a
# second tclsh process: this same script, re-run with "load".
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl>
#       <path to gate_netlist_clean.v fixture>
#   or: load <le_tcl module> <le_tcl_procs.tcl> <.led file> <expected nets>
#       <names of the dont_touch and size_only instances>

proc check {what expected actual} {
    if {$expected ne $actual} {
        puts stderr "FAIL: $what - expected {$expected}, got {$actual}"
        exit 1
    }
    puts "ok: $what = {$actual}"
}

if {[lindex $argv 0] eq "load"} {
    lassign $argv - module_path procs_path db_path expected_nets marked
    load $module_path le_tcl
    source $procs_path
    check "read_db -no_session return code" 0 [read_db -no_session $db_path]
    check "net count after read_db" $expected_nets [llength [get_nets -of [get_schematics -of [get_designs top]]]]
    current_schematic [get_schematics -of [get_designs top]]
    check "marked instances after read_db" $marked [lmap property {.dont_touch .size_only} {
        get_properties [get_instances -filter "$property == true"] .name
    }]
    check "second read_db into the now non-empty session fails" 1 [expr {[read_db $db_path] != 0}]
    exit 0
}

if {[llength $argv] != 3} {
    puts stderr "usage: native_db_test.tcl <le_tcl.so> <le_tcl_procs.tcl> <gate_netlist_clean.v>"
    exit 2
}
lassign $argv module_path procs_path sv_path

load $module_path le_tcl
source $procs_path

check "read_verilog return code" 0 [read_verilog -netlist -library sv_lib $sv_path]
set nets [llength [get_nets -of [get_schematics -of [get_designs top]]]]
puts "ok: top has $nets nets"
current_schematic [get_schematics -of [get_designs top]]
lassign [get_instances] first second
update_instance $first -dont_touch true
update_instance $second -size_only true
check "a length still needs a technology" 1 [catch {update_instance $first -location {1 2}} message]
check "its message" 1 [string match "*no Technology has been read yet*" $message]
set marked [list [get_properties $first .name] [get_properties $second .name]]

# [pid]: tests run in parallel, and other build trees may run this one too.
set tmp_dir [file join [expr {[info exists ::env(TMPDIR)] ? $::env(TMPDIR) : "/tmp"}] native_db_test_[pid]]
file mkdir $tmp_dir
set db_path [file join $tmp_dir "native_db_test.led"]
check "write_db result" "" [write_db $db_path]
check "db file exists" 1 [file exists $db_path]

set info [db_info $db_path]
check "db_info reports the same schema" 1 [string match "*same schema*" $info]
check "db_info lists Net" 1 [string match "*Net *" $info]
check "db_info on a missing file errors" 1 [catch {db_info $db_path.missing}]
check "write_db with no filename errors" 1 [catch {write_db}]
check "db_info: a session is saved by default" 1 [string match "*session: yes*" $info]
set bare_path [file join $tmp_dir "native_db_test_bare.led"]
check "write_db -no_session result" "" [write_db -no_session $bare_path]
check "db_info: -no_session saves none" 1 [string match "*session: no*" [db_info $bare_path]]
check "-no_session in either position" "" [write_db $bare_path -no_session]
file delete $bare_path
check "write_db with two filenames errors" 1 [catch {write_db a.led b.led}]
check "read_db -help" 1 [string match "read_db*" [read_db -help]]
check "db_info: nothing to migrate" 1 [string match "*migrations to run: none*" $info]
set migrated_path [file join $tmp_dir "native_db_test_migrated.led"]
check "migrate_db summary" 1 [string match "migrated *" [migrate_db $db_path $migrated_path]]
check "migrate_db keeps the session" 1 [string match "*session: yes*" [db_info $migrated_path]]
file delete $migrated_path
check "migrate_db on a missing file errors" 1 [catch {migrate_db $db_path.missing $migrated_path}]
check "migrate_db needs two filenames" 1 [catch {migrate_db $db_path}]

check "_expand_path ~" $::env(HOME) [_expand_path ~]
check "_expand_path ~/a" "$::env(HOME)/a" [_expand_path ~/a]
check "_expand_path absolute" /abs/a [_expand_path /abs/a]
check "_expand_path relative" rel/a [_expand_path rel/a]
check "_expand_path ~user is left alone" ~other/a [_expand_path ~other/a]
check "_expand_path inner ~" a~b [_expand_path a~b]
set real_home $::env(HOME)
set ::env(HOME) [file join $tmp_dir "home"]
file mkdir $::env(HOME)
check "write_db ~/..." "" [write_db -no_session ~/tilde.led]
check "write_db ~/... lands in HOME" 1 [file exists [file join $::env(HOME) tilde.led]]
check "db_info ~/..." 1 [string match "*session: no*" [db_info ~/tilde.led]]
check "migrate_db ~/... ~/..." 1 [string match "migrated *" [migrate_db ~/tilde.led ~/tilde2.led]]
file delete -force $::env(HOME)
set ::env(HOME) $real_home

set output [exec [info nameofexecutable] [info script] load $module_path $procs_path $db_path $nets $marked]
puts $output
file delete -force $tmp_dir
puts "all native db checks passed"
