# A core or extension command that fails rolls back its own edits; user
# code around it (loops, user procs, sourced scripts) keeps what ran
# before it. Through the real Tcl layer: the rollback traces in
# le_tcl_procs.tcl and le_repl_eval.
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl>

if {[llength $argv] != 2} {
    puts stderr "usage: rollback_test.tcl <le_tcl.so> <le_tcl_procs.tcl>"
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

load $module_path le_tcl
source $procs_path

proc libraries {} { lsort [get_libraries] }

# Stand in for an extension's commands: registered, and traced by the same
# call le_shell makes after sourcing its procs.
proc core_creates_then_fails {name} {
    create_library -name $name
    error "core_creates_then_fails: boom"
}
register_command_help core_creates_then_fails "core_creates_then_fails <name>" "Test command." {}
proc core_catches_inner_failure {} {
    catch {core_creates_then_fails inner}
    create_library -name after_inner
}
register_command_help core_catches_inner_failure "core_catches_inner_failure" "Test command." {}
_trace_rollback_commands

# Not registered: user procs.
proc user_creates_then_fails {} {
    create_library -name user_a
    core_creates_then_fails user_b
}

# --- outside a typed command (a batch script) ---

check "failing core proc" 1 [catch {core_creates_then_fails batch}]
check "failing core proc's edit rolled back" {} [libraries]
create_library -name batch_kept
check "each core command is its own undo step" 1 [undo_command]
check "undo removed it" {} [libraries]
check "a failing command left nothing to undo" 0 [undo_command]

# --- a typed line ---

# le_repl_eval reports an error as its result rather than raising it.
le_repl_eval {create_library -name a; core_creates_then_fails b}
check "only the failing command rolled back" {library:a} [libraries]
check "the typed line is one undo step" 1 [undo_command]
check "undo removed what it kept" {} [libraries]

# A loop failing on its third iteration keeps the first two.
le_repl_eval {
    foreach name {loop1 loop2 loop3} {
        if {$name eq "loop3"} {
            core_creates_then_fails $name
        }
        create_library -name $name
    }
}
check "loop keeps the iterations before the failure" {library:loop1 library:loop2} [libraries]
undo_command

# A user proc keeps what it did before the failing core command.
le_repl_eval user_creates_then_fails
check "user proc keeps its earlier edits" {library:user_a} [libraries]
undo_command

# A core proc that catches a failing core command keeps going from where
# that command started.
le_repl_eval core_catches_inner_failure
check "caught inner failure rolled back, the rest kept" {library:after_inner} [libraries]
undo_command

# A sourced script stops at its failing command, keeping what ran before.
set script [file tempfile script_path]
puts $script "create_library -name sourced_a\ncore_creates_then_fails sourced_b\ncreate_library -name sourced_c"
close $script
le_repl_eval [list source $script_path]
file delete $script_path
check "sourced script keeps what ran before the failure" {library:sourced_a} [libraries]
undo_command

# A generated command that fails stops the line like any other.
le_repl_eval {create_library -name gen_a; create_design -library library:missing -name d; create_library -name gen_b}
check "the line stops at the failing generated command" {library:gen_a} [libraries]
undo_command
check "all undone" {} [libraries]

puts "rollback_test: all checks passed"
