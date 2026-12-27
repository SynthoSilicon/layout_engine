# Blockages from Tcl: most have no placed instance (-placement), which can be set and
# cleared, undone, saved in a .led file and written to a DEF file.
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl> [<.led file> <DEF file>]
# read_db takes an empty session, so this runs itself again, with those files, to load them.

proc check {what expected actual} {
    if {$expected ne $actual} {
        puts stderr "FAIL: $what - expected {$expected}, got {$actual}"
        exit 1
    }
    puts "ok: $what = {$actual}"
}

lassign $argv module_path procs_path led_in def_in
load $module_path le_tcl
source $procs_path

proc placements_of {blockages} { lmap blockage $blockages { get_properties $blockage .placement } }
proc read_text {path} {
    set file [open $path]
    set text [read $file]
    close $file
    return $text
}

if {$led_in ne ""} {
    check "read_db" 0 [read_db -no_session $led_in]
    set layout [get_layouts -of [get_designs top]]
    check "the placements after read_db" {{} {} placement:u1} [placements_of [get_blockages -of $layout]]
    close [file tempfile again blockage_again_[pid].def]
    write_def -layout $layout $again
    check "the same DEF file after read_db" [read_text $def_in] [read_text $again]
    file delete $again
    exit 0
}

set technology [create_technology -database_units_microns 1000]
create_layer -technology $technology -name M1 -type ROUTING -direction H
set library [create_library -name lib]
set cell [create_design -library $library -name cell]
set design [create_design -library $library -name top]
set layout [create_layout -design $design]
current_layout $layout
set u1 [create_placement -layout $layout -reference_design $cell -name u1 -placement_status PLACED -location {0 0}]

set routing [le_repl_eval "create_blockage -layout $layout -kind ROUTING -layer_name M1"]
check "without a placement" {} [get_properties $routing .placement]
le_repl_eval undo
check "undo takes it away" {} [get_blockages -of $layout]
le_repl_eval redo
check "redo brings it back" [list $routing] [get_blockages -of $layout]
create_shape -blockage $routing -layer layer:M1 -rects {{{1 1} {2 2}}}

set placing [create_blockage -layout $layout -kind PLACEMENT]
create_shape -blockage $placing -purpose PLACEMENT_BLOCKAGE -rects {{{3 3} {4 4}}}
set scoped [create_blockage -layout $layout -kind PLACEMENT -placement $u1]
create_shape -blockage $scoped -purpose PLACEMENT_BLOCKAGE -rects {{{5 5} {6 6}}}
check "with a placement" $u1 [get_properties $scoped .placement]

le_repl_eval "update_blockage $scoped -placement {}"
check "cleared" {} [get_properties $scoped .placement]
le_repl_eval undo
check "undo brings it back" $u1 [get_properties $scoped .placement]
le_repl_eval "update_blockage $scoped -is_soft true"
check "left alone by another change" $u1 [get_properties $scoped .placement]
check "one that isn't there is an error" 1 [catch {create_blockage -layout $layout -kind PLACEMENT -placement placement:top/u2}]

close [file tempfile def blockage_[pid].def]
write_def $def
set text [read_text $def]
check "one component in the DEF file" 1 [regexp -all {\+ COMPONENT u1} $text]
check "and the routing layer" 1 [regexp -all {LAYER M1} $text]
close [file tempfile led blockage_[pid].led]
write_db -no_session $led
if {[catch {exec [info nameofexecutable] [info script] $module_path $procs_path $led $def} said]} {
    puts stderr $said
    exit 1
}
file delete $def $led
puts "all blockage checks passed"
