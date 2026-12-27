# Global routes from Tcl (docs/GLOBAL_ROUTES.md): create, search, update,
# write_def leaving them out, and delete.
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl>

proc check {what expected actual} {
    if {$expected ne $actual} {
        puts stderr "FAIL: $what - expected {$expected}, got {$actual}"
        exit 1
    }
    puts "ok: $what = {$actual}"
}

lassign $argv module_path procs_path
load $module_path le_tcl
source $procs_path

set technology [create_technology -database_units_microns 1000]
create_layer -technology $technology -name M2 -type ROUTING -direction H
create_layer -technology $technology -name M3 -type ROUTING -direction V
set library [create_library -name lib]
set design [create_design -library $library -name top]
set layout [create_layout -design $design]
current_schematic [create_schematic -design $design]
current_layout $layout
create_net -schematic [current_schematic] -name n1

set route [create_global_route -layout $layout -net net:n1 -source script -layers {layer:M2 layer:M3} \
    -wire_layer {0 1} -wire_x1 {1.0 4.0} -wire_y1 {1.0 1.0} -wire_x2 {4.0 4.0} -wire_y2 {1.0 9.0} \
    -via_x {4.0} -via_y {1.0} -via_from {0} -via_to {1}]
check "of its net" [list $route] [get_global_routes -of net:n1]
check "of the layout" [list $route] [get_global_routes -of $layout]
check "net" net:n1 [get_properties $route .net]
check "layers" {layer:M2 layer:M3} [get_properties $route .layers]
check "wire_y2, in microns" {1.0 9.0} [lmap y [get_properties $route .wire_y2] {format %.1f $y}]
check "no widths" {} [get_properties $route .wire_width]
update_global_route $route -wire_width {0.2 0.4}
check "widths" {0.2 0.4} [lmap w [get_properties $route .wire_width] {format %.1f $w}]

close [file tempfile def global_route.def]
write_def $def
set file [open $def]
check "write_def leaves it out" 0 [string match *n1* [read $file]]
close $file
file delete $def

delete_global_route $route
check "deleted" {} [get_global_routes -of $layout]
puts "PASS"
