# Regression check for the integrated help system:
# the ::command_help registry, help/man/complete_command/
# generate_command_docs (le_tcl_procs.tcl), and the generated -help
# support/registration calls (le_tcl_procs_generated_tcl_j2.py) for
# get_<type>/create_<type>/update_<type>. No LEF fixture needed -
# complete_command's dot-path completion is pure static schema metadata
# (::property_scalars/::property_hops), never a live query, so a
# friendly-id token like "shape:0" works fine as a completion seed even
# though no such Shape actually exists in an empty session.
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl>

if {[llength $argv] != 2} {
    puts stderr "usage: help_test.tcl <le_tcl.so> <le_tcl_procs.tcl>"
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

proc check_true {what actual} {
    if {!$actual} {
        puts stderr "FAIL: $what - expected true, got {$actual}"
        exit 1
    }
    puts "ok: $what"
}

proc check_contains {what haystack needle} {
    check_true "$what (looking for \"$needle\")" [expr {[string first $needle $haystack] >= 0}]
}

load $module_path le_tcl
source $procs_path

# --- help ---

set help_output [help get_*]
check_contains "help get_* mentions get_terminals" $help_output "get_terminals"
check_contains "help get_* mentions get_shapes" $help_output "get_shapes"
check_true "help matches multiple commands" [expr {[llength [split $help_output "\n"]] > 1}]

check "help with no matches" \
    "help: no commands match \"no_such_command_*\"" \
    [help no_such_command_*]

# --- man ---

set man_output [man get_terminals]
check_contains "man get_terminals includes its own usage" $man_output "get_terminals"
check_contains "man get_terminals includes an Options: table" $man_output "Options:"
check_contains "man get_terminals documents -filter" $man_output "-filter"
check_contains "man get_terminals documents -help" $man_output "-help"

if {[catch {man no_such_command} err]} {
    puts "ok: man rejects an unregistered command ($err)"
} else {
    puts stderr "FAIL: man accepted an unregistered command name"
    exit 1
}

# --- help and man on a terminal ---
check "output to a pipe has no width" 0 \
    [exec [info nameofexecutable] << "load [list $module_path] le_tcl; puts \[terminal_columns_cmd\]"]
check "text wraps at spaces" {{one two} three averyverylongword {four five}} [_wrap_text "one two three averyverylongword four five" 9]
check "a word that just fits stays on its line" {{one two} three} [_wrap_text "one two three" 7]
check "a text's own line breaks stay" {one {} {two three}} [_wrap_text "one\n\ntwo  three" 20]
check "no text is no lines" {} [_wrap_text "" 20]
set pairs {{a "one two three four five six seven eight"} {long "nine"}}
check "wrapped beside the label" \
    [list "a     one two three four five six\n      seven eight" "long  nine"] [_two_columns $pairs 38]
check "wrapped below the label where there is no room beside it" \
    [list "  a\n      one two three\n      four five six\n      seven eight" "  long\n      nine"] [_two_columns $pairs 21 "  "]
check "one line each off a terminal" \
    [list "a     one two three four five six seven eight" "long  nine"] [_two_columns $pairs 0]

rename terminal_columns_cmd real_terminal_columns_cmd
proc terminal_columns_cmd {} { return 0 }
set one_line [help get_p*]
set one_line_man [man get_properties]
foreach columns {60 100 250} {
    proc terminal_columns_cmd {} [list return $columns]
    foreach {what wrapped plain} [list "help" [help get_p*] $one_line "man" [man get_properties] $one_line_man] {
        # The usage line of man isn't wrapped, so it can be copied.
        set body [expr {$what eq "man" ? [string range $wrapped [string first "\n" $wrapped] end] : $wrapped}]
        foreach line [split $body "\n"] {
            check_true "$what fits $columns columns" [expr {[string length $line] < $columns}]
        }
        check "$what at $columns columns has the same words" [regexp -all -inline {\S+} $plain] [regexp -all -inline {\S+} $wrapped]
    }
    check "an empty line between commands at $columns columns" [llength [lsearch -all -inline -glob [dict keys $::command_help] get_p*]] \
        [expr {[regexp -all "\n\n" [help get_p*]] + 1}]
}
rename terminal_columns_cmd {}
rename real_terminal_columns_cmd terminal_columns_cmd

# --- generated -help (get_<type>/create_<type>/update_<type>) ---

check_contains "get_terminals -help returns its own usage" [get_terminals -help] "get_terminals"

set create_help [create_terminal -help]
check_contains "create_terminal -help mentions -name" $create_help "-name"
check_contains "create_terminal -help mentions -direction" $create_help "-direction"

set update_help [update_terminal bogus_id -help]
check_contains "update_terminal <id> -help never touches <id>" $update_help "update_terminal"

# Regression: update_<type> takes a *mandatory* leading positional (id),
# so calling it as bare `update_<type> -help` with no id at all binds
# "-help" to id, leaving args empty - a real bug where this fell through
# to "at least one -flag is required" instead of returning the usage.
set update_help_no_id [update_terminal -help]
check_contains "update_terminal -help (no id at all) still returns its own usage" \
    $update_help_no_id "update_terminal"

# Same bug, same fix, in the hand-written open_design (its own leading
# positional is `name`, not `id`).
set open_design_help [open_design -help]
check_contains "open_design -help (no name at all) still returns its own usage" \
    $open_design_help "open_design"

# --- registration covers every generated command ---

check_true "get_terminals is registered with real options" \
    [expr {[llength [dict get $::command_help get_terminals options]] > 0}]
check_true "create_terminal is registered with real options" \
    [expr {[llength [dict get $::command_help create_terminal options]] > 0}]
check_true "update_terminal is registered with real options" \
    [expr {[llength [dict get $::command_help update_terminal options]] > 0}]

# --- complete_command: command-name completion ---

check_true "complete_command completes get_t* to include get_terminals" \
    [expr {"get_terminals" in [complete_command {get_t}]}]
check_true "complete_command with no input suggests every command" \
    [expr {[llength [complete_command {}]] == [llength [dict keys $::command_help]]}]

# Command-name completion also has to work right after "[" - Tcl command
# substitution nested inside another command's own argument (e.g.
# `set t [get_`) - both glued (no space after "[") and separated (a
# space after "[" makes it its own token) forms. A glued candidate is
# itself an unbalanced-bracket token (same reasoning as a -filter
# candidate's own leading brace - see the dot-path tests below), so it's
# compared as a plain string via `check`, not list membership.
check "complete_command completes a command name glued right after \[" \
    {[get_technologies} [complete_command "set t \[get_technol"]
check_true "complete_command completes a command name after \[ with a space" \
    [expr {"get_technologies" in [complete_command "set t \[ get_technol"]}]
check_true "complete_command completes a command name nested inside another command's own argument" \
    [expr {"\[get_terminals" in [complete_command "get_properties \[get_ter"]}]

# --- complete_command: flag completion ---

check_true "complete_command completes get_terminals -f* to include -filter" \
    [expr {"-filter" in [complete_command {get_terminals -f}]}]
check "complete_command flag completion on an unregistered command" \
    {} [complete_command {no_such_command -f}]

# Flag/dot-path completion for a *nested* command's own arguments (once
# its name has already been typed, unlike the command-name-completion
# cases above) needs that command's own options, not the outer command's
# - both glued and separated bracket forms, and confirms a *closed*
# bracket correctly falls back to the outer scope again.
check_true "complete_command completes a nested command's own flag (glued bracket)" \
    [expr {"-filter" in [complete_command "set t \[get_terminals -f"]}]
check_true "complete_command completes a nested command's own flag (separated bracket)" \
    [expr {"-filter" in [complete_command "set t \[ get_terminals -f"]}]
# A brace-prefixed candidate (see the top-level -filter tests above) is
# its own unbalanced-bracket-and-brace token, not a well-formed Tcl list
# element - compared as a plain string via `check`, not list membership.
check "complete_command completes a dot-path inside a nested command's own -filter value" \
    "\{.direction" [complete_command "get_properties \[get_terminals -filter \{.dir"]
check "complete_command flag completion returns to the outer scope once its bracket has closed" \
    {} [complete_command "set t \[get_terminals\] -f"]

# --- complete_command: dot-path completion (no LEF/live objects needed -
# see this file's own header comment) ---

check_true "complete_command completes a single-level property path" \
    [expr {".layer" in [complete_command {get_properties shape:0 .lay}]}]
check_true "complete_command completes a chained-hop property path" \
    [expr {".terminal_port.terminal" in [complete_command {get_properties shape:0 .terminal_port.te}]}]
check "complete_command completes a value hop as a path's first segment" \
    {.segments} [complete_command {get_properties wire:0 .seg}]
check "complete_command completes an object hop after another hop" \
    {.wires.layer} [complete_command {get_properties route:x .wires.lay}]
check "complete_command never completes a value hop after another hop" \
    {} [complete_command {get_properties route:x .wires.seg}]
check "complete_command dot-path completion outside get_properties/report_properties" \
    {} [complete_command {get_terminals .lay}]
check "complete_command dot-path completion with no resolvable seed token" \
    {} [complete_command {get_properties .lay}]

# --- complete_command: dot-path completion inside a get_<type> command's
# own -filter value (this section's own request) - seeded from
# ::get_command_class (the command's own class), not a friendly-id
# token, since a -filter expression never has one. Every test line here
# is built via `set line "..."` (double-quoted, not {}-quoted) since the
# partial input being completed is deliberately an *unbalanced* brace
# (e.g. "-filter {.dir", the opening brace with no close yet) - writing
# that literally as a {}-quoted Tcl argument wouldn't parse. A returned
# candidate that itself starts with that same unbalanced "{" is, for the
# same reason, not test-inspectable via `in`/`llength`/`lindex` (Tcl
# list operations - it isn't a well-formed list element on its own), so
# these compare complete_command's own result directly as a plain string
# via `check`, not list membership.

check "complete_command completes a property path right after -filter's own opening brace" \
    "{.direction" [complete_command "get_terminals -filter {.dir"]
check "complete_command completes a chained-hop path inside -filter" \
    "{.terminal.name" [complete_command "get_terminal_ports -filter {.terminal.na"]
check "complete_command completes a later segment of one -filter expression" \
    ".direction" [complete_command "get_terminals -filter {.direction == INPUT || .dir"]
check "complete_command -filter dot-path completion is scoped to -filter's own value" \
    {} [complete_command "get_terminals -name IN0 .dir"]
check "complete_command -filter dot-path completion never fires for a command with no -filter flag" \
    {} [complete_command "create_terminal -filter {.dir"]

# --- complete_command: filename completion - read_lef/read_def/
# source/dump_png each take exactly one `type
# file` positional argument; every other command (get_terminals here)
# stays unaffected, same as any other positional value complete_command
# never speculatively completes. A scratch directory (not test_data/ or
# any other real fixture) keeps this deterministic regardless of what
# else happens to exist in the repo, and is cleaned up either way.

# [pid]: tests run in parallel, and other build trees may run this one too.
set scratch_dir [file join [expr {[info exists ::env(TMPDIR)] ? $::env(TMPDIR) : "/tmp"}] le_tcl_help_test_completion_scratch_[pid]]
file delete -force $scratch_dir
file mkdir $scratch_dir
file mkdir [file join $scratch_dir subdir]
close [open [file join $scratch_dir foo.lef] w]
close [open [file join $scratch_dir foobar.txt] w]
close [open [file join $scratch_dir bar.def] w]
close [open [file join $scratch_dir subdir inner.tcl] w]

check "_file_positional_name resolves dump_png's own <path> to \"path\"" \
    "path" [_file_positional_name dump_png]
check "_file_positional_name resolves read_lef's own <path> to \"path\"" \
    "path" [_file_positional_name read_lef]
check "_file_positional_name resolves read_def's own <path> to \"path\"" \
    "path" [_file_positional_name read_def]
check "_file_positional_name resolves source's own <path> to \"path\"" \
    "path" [_file_positional_name source]
check "_file_positional_name is empty for a command with no type-file positional" \
    {} [_file_positional_name get_terminals]
check "_file_positional_name is empty for an unregistered command" \
    {} [_file_positional_name help]

foreach cmd {dump_png read_lef read_def source} {
    set candidates [complete_command "$cmd [file join $scratch_dir fo]"]
    check_true "complete_command completes $cmd's own file argument to foo.lef and foobar.txt" \
        [expr {
            [file join $scratch_dir foo.lef] in $candidates
            && [file join $scratch_dir foobar.txt] in $candidates
        }]
}

check "complete_command narrows to a single file match" \
    [file join $scratch_dir foo.lef] \
    [complete_command "dump_png [file join $scratch_dir foo.]"]

check "complete_command matches a directory with a trailing slash appended" \
    "[file join $scratch_dir subdir]/" \
    [complete_command "dump_png [file join $scratch_dir sub]"]

check "complete_command lists a named directory's own contents given a trailing slash" \
    "[file join $scratch_dir subdir inner.tcl]" \
    [complete_command "dump_png [file join $scratch_dir subdir]/"]

check "complete_command never offers filename completion for an unrelated command's own positional" \
    {} [complete_command "get_terminals [file join $scratch_dir fo]"]

file delete -force $scratch_dir

# --- -help / help-system integration for read_lef/read_def/source ---

check_contains "read_lef -help returns its own usage text" [read_lef -help] "read_lef -library <name> <path>"
check_contains "read_def -help returns its own usage text" [read_def -help] "read_def -library <name> <path>"
check_contains "source -help returns its own usage text" [source -help] "source <path>"
check_contains "help r* now includes read_lef" [help r*] "read_lef"
check_contains "help r* now includes read_def" [help r*] "read_def"
check_contains "man read_lef documents its own <path> argument" [man read_lef] "LEF file to read"

# --- -help / help-system integration across every command. Two bug
# classes to guard against: (1) raw SWIG-bound commands
# (e.g. remove_shape_rect/_polygon/_path) with no Tcl-level wrapper -
# not registered, no -help, not even listed by `help` - and (2)
# already-registered hand-written commands with a fixed-arity Tcl `proc`
# signature (2+ required positionals, or 0) either errored with a
# generic "wrong # args" instead of returning their own usage text, or
# (worse) silently treated the literal string "-help" as a real
# argument value with no error at all (get_layer_visible's own
# pre-fix behavior - a genuinely wrong, non-obvious failure mode, not
# just a missing nicety).

# Whatever an extension or a test registers itself comes later, so these are
# all commands le_shell provides.
foreach command [lsort [dict keys $::command_help]] {
    set usage [dict get $::command_help $command usage]
    check_contains "the usage of $command ends with a summary" $usage " - "
    if {[catch {$command -help} result]} {
        puts stderr "FAIL: $command -help raised an error: $result"
        exit 1
    }
    check "$command -help returns its registered usage" $usage $result
}

check_contains "link takes no arguments" [catch {link extra} message]$message "1link: expected no arguments"
check_contains "set_layer_color without a color" [catch {set_layer_color M1} message]$message "1set_layer_color: expected exactly 2 arguments"

foreach {cmd expect_substr} {
    set_layer_visible          "set_layer_visible <layer_name> <visible>"
    get_layer_visible          "get_layer_visible <layer_name>"
    set_layer_selectable       "set_layer_selectable <layer_name> <selectable>"
    get_layer_selectable       "get_layer_selectable <layer_name>"
    set_purpose_visible        "set_purpose_visible <purpose> <visible>"
    get_purpose_visible        "get_purpose_visible <purpose>"
    set_purpose_selectable     "set_purpose_selectable <purpose> <selectable>"
    get_purpose_selectable     "get_purpose_selectable <purpose>"
    set_mode                   "set_mode <mode>"
    get_mode                   "get_mode"
    clear_rulers                "clear_rulers"
    deselect_all                "deselect_all"
    arm_move                    "arm_move"
    shape_rects                "shape_rects <id>"
    shape_polygons              "shape_polygons <id>"
    shape_paths                "shape_paths <id>"
    set_hierarchy_depth        "set_hierarchy_depth <depth>"
    get_hierarchy_depth        "get_hierarchy_depth"
    set_max_concurrency        "set_max_concurrency <max_concurrency>"
    get_max_concurrency        "get_max_concurrency"
    remove_shape_rect          "remove_shape_rect <id> <index>"
    remove_shape_polygon       "remove_shape_polygon <id> <polygon_index>"
    remove_shape_path          "remove_shape_path <id> <path_index>"
} {
    if {[catch {$cmd -help} result]} {
        puts stderr "FAIL: $cmd -help raised an error instead of returning usage text: $result"
        exit 1
    }
    check_contains "$cmd -help returns its own usage text" $result $expect_substr
    check_contains "help lists $cmd" [help $cmd] $cmd
    check_contains "man $cmd documents -help" [man $cmd] "-help"
}

# get_layer_visible must intercept "-help" rather than silently accept it
# as a real layer_name (no error, wrong answer) - it must be the usage
# string, not 1/0.
if {[get_layer_visible -help] eq "1" || [get_layer_visible -help] eq "0"} {
    puts stderr "FAIL: get_layer_visible -help silently treated -help as a layer name again"
    exit 1
}
puts "ok: get_layer_visible -help no longer silently misparses -help as a layer name"

# Regression for the fixed-arity-proc "-help alone doesn't fit the
# required argument count" class of bug (set_layer_visible/
# remove_shape_rect/_polygon/_path each have 2 required positionals) -
# -help must work
# with *zero* other arguments supplied, not just alongside a full,
# otherwise-valid argument list.
check_contains "set_layer_visible -help works with no other arguments at all" \
    [set_layer_visible -help] "set_layer_visible"
check_contains "remove_shape_rect -help works with no other arguments at all" \
    [remove_shape_rect -help] "remove_shape_rect"

# A too-long argument list still errors (not silently ignored/truncated)
# now that these take `args` instead of fixed positionals.
if {![catch {set_layer_visible M1 1 extra} err]} {
    puts stderr "FAIL: set_layer_visible accepted a 3rd argument without error"
    exit 1
}
check_contains "set_layer_visible with too many arguments still errors" $err "expected exactly 2 arguments"
if {![catch {remove_shape_rect shape:0 0 extra} err]} {
    puts stderr "FAIL: remove_shape_rect accepted a 3rd argument without error"
    exit 1
}
check_contains "remove_shape_rect with too many arguments still errors" $err "expected exactly 2 arguments"
puts "ok: over-long argument lists still error correctly on the newly args-based commands"

# --- generate_command_docs ---

# Every core command has a section of the reference: its class's
# tcl_category (schema.py), or ::command_categories for a hand-written one.
set unsectioned {}
foreach name [lsort [dict keys $::command_help]] {
    set info [dict get $::command_help $name]
    if {![dict exists $info extension] && (![dict exists $info category] || [dict get $info category] ni $::command_reference_sections)} {
        lappend unsectioned $name
    }
}
check "every core command has a section (add it to ::command_categories or tcl_category)" {} $unsectioned

set docs [generate_command_docs]
check_contains "generate_command_docs includes a top-level heading" $docs "# TCL Command Reference"
check_contains "generate_command_docs includes get_terminals" $docs "### get_terminals"
check_contains "generate_command_docs includes create_terminal" $docs "### create_terminal"
check_contains "generate_command_docs includes report_properties (hand-written)" $docs "### report_properties"
check_contains "the reference starts with its contents" $docs "## Contents\n\n- \[Technology\](#technology)"
# Each command under its own section: the sections in order, and a command
# between its section's heading and the next.
proc section_of {docs name} {
    set at [string first "\n### $name\n" $docs]
    set section {}
    foreach candidate $::command_reference_sections {
        set heading [string first "\n## $candidate\n" $docs]
        if {$heading >= 0 && $heading < $at} {
            set section $candidate
        }
    }
    return $section
}
check "get_layers is under Technology" Technology [section_of $docs get_layers]
check "create_terminal is under Abstract" Abstract [section_of $docs create_terminal]
check "read_def is under Layout" Layout [section_of $docs read_def]
check "get_nets is under Schematic" Schematic [section_of $docs get_nets]
check "set_purpose_visible is under GUI" GUI [section_of $docs set_purpose_visible]
check "set_label_max_size is under Settings" Settings [section_of $docs set_label_max_size]
check "write_db is under General" General [section_of $docs write_db]
check_contains "a section lists its commands as links" $docs "\[`get_layers`\](#get_layers)"

# A command an extension adds is tagged with it, explicitly or while
# le_shell sources that extension's procs (::le_extension), and left out of
# the core reference - though `help` still lists it.
register_command_help test_ext_explicit "test_ext_explicit" "An extension's command." {} {extension test_ext}
set ::le_extension test_ext
register_command_help test_ext_sourced "test_ext_sourced" "Another extension's command." {}
unset ::le_extension
register_command_help test_core_command "test_core_command" "A core command." {}
check "an explicit extension attribute is kept" test_ext [dict get $::command_help test_ext_explicit extension]
check "a command registered while ::le_extension is set is that extension's" test_ext [dict get $::command_help test_ext_sourced extension]
check "a core command has no extension" 0 [dict exists $::command_help test_core_command extension]
set docs [generate_command_docs]
check "the reference leaves an extension's commands out" -1 [string first "### test_ext_" $docs]
check_contains "the reference keeps core commands" $docs "### test_core_command"
check_contains "help still lists an extension's commands" [help test_ext_*] "test_ext_explicit"
# A build with the hello_ext example extension generates its classes'
# commands, tagged with it.
if {[dict exists $::command_help create_hello_pin]} {
    check "a generated command for an extension's class names the extension" hello_ext [dict get $::command_help create_hello_pin extension]
    check "the reference leaves generated extension commands out" -1 [string first "### create_hello_pin" $docs]
    # Nor what it adds to core commands: owner options and purposes.
    check "the reference leaves an extension's owner option out of create_shape" -1 [string first "hello_pin" $docs]
    check "the reference lists only core's purposes" -1 [string first "helloPin" $docs]
    check_contains "man still shows the extension's owner option" [man create_shape] "-hello_pin"
    check_contains "man still lists the extension's purposes" [man set_purpose_visible] "helloPin"
}

# --- The shared option parser (_parse_options, _require_options,
# _return_usage_if_help) ---
proc error_of {script} {
    catch {uplevel 1 $script} message
    return $message
}
check "-help returns the registered usage" [dict get $::command_help write_def usage] [write_def -help]
check "-help after other words still returns usage" [dict get $::command_help write_def usage] [write_def out.def -help]
check "a generated update_<type> -help in the id slot returns usage" [dict get $::command_help update_terminal usage] [update_terminal -help]
check "an unknown -flag value pair names the command" "create_terminal: unknown flag -bogus" \
    [error_of {create_terminal -bogus 1}]
check "a positional command's value flag without a value" "write_def: -layout requires a value" \
    [error_of {write_def -layout}]
check "a missing required flag names it" "create_terminal: -name is required" \
    [error_of {create_terminal -abstract abstract:NONE -direction INPUT}]
check "read_verilog without -netlist or -rtl" "read_verilog: exactly one of -netlist or -rtl is required" \
    [error_of {read_verilog -library lib a.v}]
check "read_verilog with both" "read_verilog: -netlist and -rtl are mutually exclusive" \
    [error_of {read_verilog -library lib -netlist -rtl a.v}]

set opts [_parse_options demo {-a 1 -b {}} {x -b 2 y -s z} {-s -t} words]
check "positional mode collects the other words in order" {x y z} $words
check "positional mode applies value flags over defaults" {-a 1 -b 2 -s 1 -t 0} $opts
check "pairs mode returns every default" {-a 1 -b 3} [_parse_options demo {-a 1 -b {}} {-b 3}]

puts "le_tcl help system test passed"
