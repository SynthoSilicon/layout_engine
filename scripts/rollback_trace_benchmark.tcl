# Times core commands with and without the rollback traces
# (le_tcl_procs.tcl's "Rollback on failure"): per call, best of 5 runs.
#
# usage: tclsh scripts/rollback_trace_benchmark.tcl <build_release/le_tcl.so> src/tcl/le_tcl_procs.tcl

lassign $argv module_path procs_path
load $module_path le_tcl
source $procs_path

set small [create_library -name small]
for {set i 0} {$i < 50} {incr i} { create_design -library $small -name d$i }
set large [create_library -name large]
begin_command setup
for {set i 0} {$i < 20000} {incr i} { create_design -library $large -name d$i }
end_command 1

proc best {script n} {
    set best 1e18
    for {set r 0} {$r < 5} {incr r} {
        set t [lindex [time $script $n] 0]
        if {$t < $best} { set best $t }
    }
    return $best
}

proc run_all {} {
    global small large
    set rows {}
    lappend rows [best {get_libraries} 20000]
    lappend rows [best [list get_properties $small .name] 20000]
    lappend rows [best [list update_library $small -name small] 5000]
    lappend rows [best [list get_designs -of $small] 5000]
    lappend rows [best [list get_designs -of $large] 20]
    return $rows
}

set names {get_libraries {get_properties .name} {update_library -name} {get_designs (50)} {get_designs (20000)}}
set traced [run_all]
begin_command bench
set traced_in_step [run_all]
end_command 1
foreach name [dict keys $::command_help] {
    foreach t [trace info execution ::$name] { trace remove execution ::$name {*}$t }
}
set untraced [run_all]

puts [format "%-22s %12s %16s %12s" command traced "traced, in step" untraced]
foreach name $names a $traced b $traced_in_step c $untraced {
    puts [format "%-22s %10.2fus %14.2fus %10.2fus" $name $a $b $c]
}
