# write_verilog from Tcl: its arguments, its errors, and that what it writes
# reads back as the netlist it was written from.
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl>

if {[llength $argv] != 2} {
    puts stderr "usage: write_verilog_test.tcl <le_tcl.so> <le_tcl_procs.tcl>"
    exit 2
}
lassign $argv module_path procs_path

proc check {what expected actual} {
    if {$expected ne $actual} {
        puts stderr "FAIL: $what - expected {$expected}, got {$actual}"
        exit 1
    }
    puts "ok: $what = {$actual}"
}
proc check_error {what pattern script} {
    if {![catch {uplevel 1 $script} message] || ![string match $pattern $message]} {
        puts stderr "FAIL: $what - expected an error like {$pattern}, got {$message}"
        exit 1
    }
    puts "ok: $what = {$message}"
}
proc contents {path} {
    set f [open $path]
    set text [read $f]
    close $f
    return $text
}
proc schematic_of {library design} {
    return [get_schematics -of [get_designs -filter ".library.name == $library && .name == $design"]]
}

load $module_path le_tcl
source $procs_path

close [file tempfile base le_write_verilog]
set in $base.in.v
set out $base.out.v
set f [open $in w]
puts $f {module low (input [1:0] a, output y);
  AND2 g (.A(a[0]), .B(a[1]), .Y(y));
endmodule
module top (input [1:0] a, output y, output z);
  wire [1:0] w;
  low u_low (.a(w), .y(y));
  BUF #(.DRIVE(4)) \u/0 (.A(a[0]), .Y(w[0]));
  BUF \u/1 (.A(a[1]), .Y(w[1]));
  assign z = y;
endmodule}
close $f
read_verilog -netlist -library first $in

check_error "no current schematic" "*no current Schematic*" {write_verilog $out}
check_error "no file name" "*exactly one <filename>*" {write_verilog}
check_error "two file names" "*exactly one <filename>*" {write_verilog $out $in}
check_error "a schematic that isn't there" "*does not exist*" {write_verilog -schematic schematic:99999 $out}
check_error "a token that is no schematic" "*unknown schematic*" {write_verilog -schematic bogus $out}
check "nothing written" 0 [file exists $out]

write_verilog -schematic [schematic_of first top] $out
set written [contents $out]
current_schematic [schematic_of first top]
write_verilog $out
check "the current schematic" $written [contents $out]
check "each module once" 2 [regexp -all -line {^module } $written]

read_verilog -netlist -library second $out
current_schematic [schematic_of second top]
check "instances" 3 [llength [get_instances]]
check "parameters" {DRIVE=4} [get_properties [get_instances -filter {.name == "u/0"}] .parameters]
write_verilog $out
check "written again" $written [contents $out]

# A block alone, and an error that keeps the file.
write_verilog -schematic [schematic_of second low] $out
check "one block" 1 [regexp -all -line {^module } [contents $out]]
create_net -name u_low
set kept [contents $out]
check_error "a net and an instance of one name" "*u_low*" {write_verilog $out}
check "the file is kept" $kept [contents $out]

file delete $base $in $out
puts "ok: write_verilog"
