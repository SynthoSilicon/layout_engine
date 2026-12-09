# Runs through le_shell with every extension loaded (`le test`); any error
# fails it.
if {[script_ext_greet world] ne "Hello, world!"} {
    error "script_ext_greet returned \"[script_ext_greet world]\""
}
if {![string match "*Returns a greeting*" [man script_ext_greet]]} {
    error "script_ext_greet has no help"
}
puts "script_ext Tcl test passed"
