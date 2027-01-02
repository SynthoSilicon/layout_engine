# Thin -flag parsing layer over the SWIG-wrapped *_cmd shim functions
# (le_tcl_shim.hpp/.cpp) - Tcl's own `-flag value` calling convention has
# to be parsed here, since SWIG-wrapped C++ functions are always
# positional (the C++ shim owns session state + command logic, Tcl owns
# flag parsing). Sourced by anything that loads the le_tcl module and
# wants the ergonomic command surface rather than the raw *_cmd forms.
#
# Also owns every piece of the CRUD/search surface that's better built in
# Tcl than in C++: property tables and search-result/shape-list
# aggregation (properties_for_token, shape_rects, ...) loop over the
# shim's plain count+by-index accessors and build a real Tcl dict/list
# with `dict set`/`lappend` - correct quoting by construction, unlike
# hand-rolled string-building in C++ (see le_tcl_shim.hpp's own
# "property tables and search results" comment). Coordinate lists
# themselves (`-points {x y x y ...}`) need no such treatment here -
# le_api.i's typemap already turns a plain Tcl list into the shim's
# (const double*, int32_t count) pair directly.

set kInvalidId 4294967295

# --- Display truncation ---
#
# A single misbehaving typed command (e.g. a bare get_shapes on a design
# with thousands of shapes) shouldn't be able to dump megabytes of text
# into a console - truncates what le_repl_eval (below) returns for
# *display*, not the value itself: a script that calls
# get_shapes/get_properties/etc. directly (not through le_repl_eval)
# always gets the real, untruncated result.
set kMaxResultDisplayLength 10000
proc truncate_for_display {text} {
    global kMaxResultDisplayLength
    if {[string length $text] <= $kMaxResultDisplayLength} {
        return $text
    }
    return "[string range $text 0 [expr {$kMaxResultDisplayLength - 1}]]..truncated"
}

# --- Editing / undo-redo ---
#
# Wraps one user-typed command with undo/redo transaction recording +
# command-recall logging - the single bracket point every REPL-style
# caller (le_shell's interactive loop, and commands the GUI queues)
# uses instead of raw Tcl_Eval, so a typed command is exactly as
# undoable (Ctrl-Z/Ctrl-Shift-Z) as a GUI edit like Move. Every command,
# successful or not, gets added to command_history (a failed command is
# exactly the one a user most wants back, to recall and edit into a
# working one). The returned result is truncate_for_display()'d - what a
# script gets from evaluating the *same command text* itself, bypassing
# le_repl_eval, is unaffected. `uplevel #0` runs $command in the
# *global* scope, not nested inside this proc's own local one - matching
# how a real interactive shell evaluates each line at toplevel (a bare
# `set x 5` lands in global scope, not thrown away when this proc
# returns).
#
# complete_command (Tab-completion's own backing command, see below) is
# the one command skipped entirely - not just excluded from the recall
# log/truncation afterward, since it's a pure read with nothing to undo:
# every Tab press would otherwise pollute command_history with its own
# "complete_command ..." entry, and its result is a candidate list
# parsed programmatically, not display text - truncating it mid-candidate
# would corrupt that list, not just shorten a printout.
# help/man/generate_command_docs are still recorded normally (a user
# typing `help` may well want it back via Up-arrow) but are exempted
# from truncation alone, right below - see that check's own comment.
# The command name is the line's first word: `lindex` reads it the way Tcl
# would dispatch it ("complete_command {foo bar}" too), but a valid
# command needn't be a valid list (`puts [expr {6*7}]` isn't), so such a
# line falls back to its first whitespace-delimited word.
proc le_repl_eval {command} {
    if {[catch {lindex $command 0} command_name]} {
        set command_name ""
        regexp {^\s*(\S+)} $command -> command_name
    }
    if {$command_name eq "complete_command"} {
        catch {uplevel #0 $command} result
        return $result
    }
    begin_command $command
    set code [catch {uplevel #0 $command} result]
    # Kept even on an error: the failing command has rolled back its own
    # edits (the rollback traces below), and what ran before it stays.
    end_command 1
    # help/man/generate_command_docs build and *return* their own listing
    # as a plain string rather than printing it via `puts`, so mechanically
    # they look just like a risky get_<type> query's own return value -
    # but they're bounded, deliberately-readable reference text (sized by
    # how many commands are registered, not by database content), not the
    # "single misbehaving command dumps megabytes" case truncation exists
    # for, so they're exempt the same way complete_command is (just still
    # recorded in command_history, unlike complete_command).
    if {$command_name in {help man generate_command_docs}} {
        return $result
    }
    return [truncate_for_display $result]
}

# --- Rollback on failure ---
#
# Every core and extension command is all or nothing: an execution trace
# takes a savepoint in the open undo step as the command starts (outside
# one, e.g. in a batch script, it opens a step of its own) and, if the
# command raises an error, rolls back what it did. User code - a sourced
# script, a user proc, a loop - isn't traced, so a script that fails stops
# with what ran before the failing command kept, as it was just before
# that command. Traced: every command registered with
# register_command_help (core and extensions' alike), except the ones that
# run user scripts (le_repl_eval, source) or replay the history (undo,
# redo); helpers they call aren't, as a trace costs a few microseconds a
# call. Execution traces leave proc bodies, line numbers and errorInfo as
# they are. A proc redefined later loses its trace.
set ::_rollback_scopes {}

# `reads` is command_scope_begin's: extensions hear of earlier edits before
# a command that may read what they keep.
proc _rollback_enter {reads command op} {
    lappend ::_rollback_scopes [command_scope_begin $command $reads]
}

proc _rollback_traced {name} {
    foreach trace [trace info execution ::$name] {
        if {[lindex $trace 1 0] eq "_rollback_enter"} {
            return 1
        }
    }
    return 0
}

proc _rollback_leave {command code result op} {
    set scope [lindex $::_rollback_scopes end]
    set ::_rollback_scopes [lrange $::_rollback_scopes 0 end-1]
    command_scope_end $scope [expr {$code != 1}]
}

# Traces every registered command that isn't traced yet. Called at the
# end of this file for the core's (`owner` core) and again by le_shell for
# extensions' after sourcing their procs files.
proc _trace_rollback_commands {{owner extension}} {
    foreach name [dict keys $::command_help] {
        if {$name in {le_repl_eval source undo redo} || [info commands ::$name] eq ""
            || [_rollback_traced $name]} {
            continue
        }
        # dump_png draws extensions' overlays.
        if {$owner ne "core" || $name eq "dump_png"} {
            set reads 2
        } else {
            set reads [expr {[string match get_* $name] || $name eq "report_properties"}]
        }
        trace add execution $name enter [list _rollback_enter $reads]
        trace add execution $name leave _rollback_leave
    }
}

# --- Help system ---
#
# ::command_help maps a command name to a {usage <str> description <str>
# options <list>} dict - register_command_help below is the single write
# path, called once per command right after its own `proc` definition.
# Every generated command (get_<type>/create_<type>/update_<type>)
# registers itself from generated/tcl/le_tcl_procs_generated.tcl, sourced
# further down this file; every hand-written command below registers
# itself directly, right after its own definition. help/man/
# complete_command/generate_command_docs all read purely from this
# registry - none of them re-derive metadata by invoking a command with
# -help.
#
# An `options` entry is `{-flag {type T required R description {D}}}` (or
# `{<positional> {...}}` for a plain positional parameter, which
# documents the same way but is never treated as a `-`-flag by
# complete_command's own flag-completion branch, since it doesn't start
# with `-`). `required`/`type` are always present; `type` is a
# human-readable label only (e.g. "str"/"int"/"token"/"Point..."), not
# machine-validated here - real validation still happens inside each
# command's own body, same as before this system existed.
set ::command_help [dict create]

# The section of the command reference each hand-written core command
# appears under (generated commands carry their class's, from schema.py's
# tcl_category). Every core command needs one: help_test checks.
set ::command_categories {}
foreach {_le_category _le_names} {
    Abstract {read_lef write_lef}
    Layout {read_def write_def flip_placement rotate_placement set_placement_status}
    Schematic {read_verilog write_verilog write_verilog_stubs read_spef write_spef link get_nets get_ports get_instances delete_net update_instance update_net
        schematic_show schematic_show_path schematic_show_clock schematic_show_fanin schematic_show_fanout
        schematic_hide schematic_open schematic_close schematic_collapse schematic_expand schematic_objects
        schematic_visible schematic_selectable schematic_write_svg}
    Liberty {read_liberty liberty_report}
    GUI {
        show_gui close_gui open_design zoom zoom_area set_viewport_size dump_png
        get_mode set_mode arm_move arm_resize clear_rulers
        select deselect_all get_selection delete_selected_pieces get_view_flip set_view_flip
        get_hierarchy_depth set_hierarchy_depth
        get_layer_visible set_layer_visible get_layer_selectable set_layer_selectable
        get_purpose_visible set_purpose_visible get_purpose_selectable set_purpose_selectable
        get_placement_type_visible set_placement_type_visible get_placement_type_selectable set_placement_type_selectable
        get_route_use_visible set_route_use_visible get_route_use_selectable set_route_use_selectable
        get_placement_status_visible set_placement_status_visible get_placement_status_selectable set_placement_status_selectable
        get_routing_status_visible set_routing_status_visible get_routing_status_selectable set_routing_status_selectable
        get_route_shape_visible set_route_shape_visible get_route_shape_selectable set_route_shape_selectable
    }
    Settings {
        load_settings save_settings get_confirm_overwrite set_confirm_overwrite get_theme set_theme
        get_schematic_register_split set_schematic_register_split
        get_grid_spacing set_grid_spacing get_label_min_size set_label_min_size get_label_max_size set_label_max_size
        get_ruler_label_size set_ruler_label_size get_max_concurrency set_max_concurrency
        get_user_units set_user_units report_units
        get_flightline_max_fanout set_flightline_max_fanout get_undo_limit set_undo_limit
        get_placement_snap_mode set_placement_snap_mode placement_snap_mode_available
        get_shape_snap_mode set_shape_snap_mode shape_snap_mode_available
        get_layer_color set_layer_color reset_layer_color
    }
    General {
        read_db write_db db_info migrate_db unsaved_changes source
        undo redo command_history history get_properties report_properties
        shape_and shape_or shape_not shape_bbox shape_copy shape_size shape_change_layer
        shape_rects shape_to_rects shape_polygons shape_to_polygon shape_path shape_paths
        remove_shape_rect remove_shape_polygon remove_shape_path
        replace_report_table delete_report_tables write_report_csv
    }
} {
    foreach _le_name $_le_names {
        dict set ::command_categories $_le_name $_le_category
    }
}
unset _le_category _le_names _le_name

# `attributes` is an optional dict: `category <section>` places a command
# in the reference (defaulting to ::command_categories), and `extension
# <name>` marks a command an extension adds - generated ones pass it, and
# one registered while le_shell sources an extension's procs
# (::le_extension) gets it too - so the core command reference
# (generate_command_docs) leaves it out.
#
# `usage` is `<command> <args...> \[-help\] - <one-line summary>`, the one
# copy of what the command's -help returns (_return_usage_if_help).
proc register_command_help {name usage description options {attributes {}}} {
    if {![dict exists $attributes extension] && [info exists ::le_extension]} {
        dict set attributes extension $::le_extension
    }
    if {![dict exists $attributes category] && [dict exists $::command_categories $name]} {
        dict set attributes category [dict get $::command_categories $name]
    }
    dict set ::command_help $name [dict merge $attributes [dict create usage $usage description $description options $options]]
}

# --- Option parsing shared by every command ---

# Makes the calling command return its registered usage line when
# `arguments` include -help anywhere.
proc _return_usage_if_help {command arguments} {
    if {[lsearch -exact $arguments -help] >= 0} {
        return -level 2 [dict get $::command_help $command usage]
    }
}

# Whether `flag` is one of the `-flag value` pairs in `arguments`, whatever
# its value - so a list flag given as {} (clear the list) differs from one
# left out (leave it unchanged).
# An optional field's update has-flag: 1 given a value, 2 given as {}
# (clear it), 0 left out.
proc _clearable_flag {arguments flag value} {
    if {$value ne {}} {
        return 1
    }
    return [expr {[_flag_given $arguments $flag] ? 2 : 0}]
}

# A bool field's update arguments: whether `flag` is given, and its value. An
# empty value is an error, as a bool field can't be cleared.
proc _bool_flag {command arguments flag value} {
    if {![_flag_given $arguments $flag]} {
        return {0 0}
    }
    if {![string is boolean -strict $value]} {
        error "$command: $flag expects true or false, got \"$value\""
    }
    return [list 1 [expr {$value ? 1 : 0}]]
}

proc _flag_given {arguments flag} {
    foreach {given value} $arguments {
        if {$given eq $flag} {
            return 1
        }
    }
    return 0
}

# Parses `arguments` for `command` into a dict: every flag of `defaults`
# (flag -> default value) with the given ones applied. Without
# `positional_var`, `arguments` are `-flag value` pairs and anything else
# is an unknown flag. With it, each of `switches` is a bare flag (1 if
# given, else 0), a flag of `defaults` takes the next word, and every other
# word is appended to the caller's `positional_var`, in order.
proc _parse_options {command defaults arguments {switches {}} {positional_var {}}} {
    set opts $defaults
    if {$positional_var eq {}} {
        foreach {flag value} $arguments {
            if {![dict exists $defaults $flag]} {
                error "$command: unknown flag $flag"
            }
            dict set opts $flag $value
        }
        return $opts
    }
    upvar 1 $positional_var positional
    set positional {}
    foreach flag $switches {
        dict set opts $flag 0
    }
    for {set i 0} {$i < [llength $arguments]} {incr i} {
        set word [lindex $arguments $i]
        if {$word in $switches} {
            dict set opts $word 1
        } elseif {[dict exists $defaults $word]} {
            if {[incr i] >= [llength $arguments]} {
                error "$command: $word requires a value"
            }
            dict set opts $word [lindex $arguments $i]
        } else {
            lappend positional $word
        }
    }
    return $opts
}

# Fails with "<command>: <flag> is required" for the first of `required`
# that `opts` (a _parse_options result) leaves empty.
proc _require_options {command opts required} {
    foreach flag $required {
        if {[dict get $opts $flag] eq {}} {
            error "$command: $flag is required"
        }
    }
}

# The tokens `value` names: one token, or a list of them. A token holds a
# space only when its object's name does. Given bare, such a token reads
# as a list of words some of which have no `kind:` prefix, so a value
# with any word that isn't a token is one token. A bare token (one
# starting `kind:`) is kept as written, less any whitespace after it,
# since reading it as a list element would drop its backslashes - unless
# it is just how Tcl writes a list of that one element (`net:a\{b`, for
# the name `a{b`).
proc _token_list {value} {
    if {[catch {llength $value} count]} {
        return [list $value]
    }
    if {$count <= 1} {
        if {$count == 1 && [regexp {^[A-Za-z_][A-Za-z0-9_]*:} $value] && $value ne [list [lindex $value 0]]} {
            return [list [string trimright $value]]
        }
        return $value
    }
    foreach word $value {
        if {[string first : $word] < 1} {
            return [list $value]
        }
    }
    return $value
}

# `text` as lines of at most `width` characters, broken at spaces. A longer
# word gets a line of its own. The text's own line breaks are kept.
proc _wrap_text {text width} {
    set lines {}
    foreach paragraph [split $text "\n"] {
        set line ""
        foreach word [regexp -all -inline {\S+} $paragraph] {
            if {$line ne "" && [string length $line] + 1 + [string length $word] > $width} {
                lappend lines $line
                set line ""
            }
            append line [expr {$line eq "" ? "" : " "}] $word
        }
        lappend lines $line
    }
    return $lines
}

# {label text} pairs as two columns, for a terminal `columns` wide: one
# string for each pair, its text wrapped beside its label or, where that
# leaves too little room, below it. With `columns` 0 (output to a file or
# pipe) each pair is a single line, which a script can search.
proc _two_columns {pairs columns {indent ""}} {
    set label_width 0
    foreach pair $pairs {
        set label_width [expr {max($label_width, [string length [lindex $pair 0]])}]
    }
    set margin [expr {[string length $indent] + $label_width + 2}]
    # The last column stays empty: some terminals wrap a line that fills it.
    set room [expr {$columns - 1 - $margin}]
    set entries {}
    foreach pair $pairs {
        lassign $pair label text
        if {$columns <= 0} {
            lappend entries [format "%s%-*s  %s" $indent $label_width $label $text]
        } elseif {$room >= 30} {
            set lines [_wrap_text $text $room]
            set entry [format "%s%-*s  %s" $indent $label_width $label [lindex $lines 0]]
            foreach line [lrange $lines 1 end] {
                append entry "\n" [string repeat " " $margin] $line
            }
            lappend entries $entry
        } else {
            set entry $indent$label
            foreach line [_wrap_text $text [expr {max(1, $columns - 5 - [string length $indent])}]] {
                append entry "\n$indent    " $line
            }
            lappend entries $entry
        }
    }
    return $entries
}

# `help ?pattern?` - one entry per registered command whose name matches
# `pattern` (Tcl `string match` glob syntax, default `*` - every
# command), e.g. `help get_*` lists every search command. Just the bare
# command name (no argument/flag syntax - see `man <name>` for that) and
# its own description, names padded to the longest match so every
# description column lines up. On a terminal, descriptions are wrapped to its
# width with an empty line between commands (_two_columns). Returns the
# joined text (not puts - see le_tcl_procs.tcl's own get_properties for
# why: usable both interactively and captured into a variable).
proc help {{pattern *}} {
    set names [lsort [dict keys $::command_help]]
    set matches [lsearch -all -inline -glob $names $pattern]
    if {[llength $matches] == 0} {
        return "help: no commands match \"$pattern\""
    }
    set pairs {}
    foreach name $matches {
        lappend pairs [list $name [dict get $::command_help $name description]]
    }
    set columns [terminal_columns_cmd]
    return [join [_two_columns $pairs $columns] [expr {$columns > 0 ? "\n\n" : "\n"}]]
}

# The `<command> <args...>` portion of a registered usage string, with
# its own trailing ` - <description>` dropped - every usage string ends
# with that suffix (see register_command_help's own callers), so man/
# generate_command_docs below can show the syntax and the (fuller, not
# truncated to one line) description as two distinct sections without
# printing the same description text twice. Splits on the *first* " - "
# - safe because no flag/type fragment a usage string's own syntax
# portion ever contains that exact substring, only the description
# suffix does.
proc _usage_syntax {usage} {
    set idx [string first " - " $usage]
    if {$idx < 0} {
        return $usage
    }
    return [string range $usage 0 [expr {$idx - 1}]]
}

# `man <name>` - the full registered page for one command: its own
# `<command> <args...>` syntax line, blank line, description, then (if
# any options are registered) an Options: table - one line per flag/
# positional with its type, required/optional-ness, and description.
proc man {name} {
    if {![dict exists $::command_help $name]} {
        error "man: no such command \"$name\" - see \[help\] for the full list"
    }
    set info [dict get $::command_help $name]
    set columns [terminal_columns_cmd]
    set lines {}
    lappend lines [_usage_syntax [dict get $info usage]]
    lappend lines ""
    if {$columns > 0} {
        lappend lines {*}[_wrap_text [dict get $info description] [expr {$columns - 1}]]
    } else {
        lappend lines [dict get $info description]
    }
    set options [dict get $info options]
    if {[llength $options] > 0} {
        lappend lines ""
        lappend lines "Options:"
        set pairs {}
        foreach opt $options {
            lassign $opt flag meta
            set required [expr {[dict get $meta required] ? "required" : "optional"}]
            lappend pairs [list "$flag <[dict get $meta type]> ($required)" [dict get $meta description]]
        }
        lappend lines {*}[_two_columns $pairs $columns "  "]
    }
    return [join $lines "\n"]
}

# `complete_command <line>` - candidate replacements for the
# whitespace-delimited token currently being typed at the end of `line`
# (a command name, a -flag, a .-prefixed property path, or a
# filesystem path, for whichever
# command's own single `type file` positional argument it is, see
# _file_positional_name), as a sorted Tcl list (empty if nothing matches
# or the token being completed isn't one of those four kinds - e.g. a
# plain positional value like a friendly-id token isn't attempted, since
# suggesting real object tokens would mean actually running a query
# while the user is still typing, not a safe/generic thing to do
# speculatively). Every candidate is a *full* replacement for that last
# token, not just a suffix, so the caller's own splice logic ("replace
# the last token with the chosen candidate") stays uniform across every
# completion kind. Pure static-metadata lookup (::command_help/
# ::property_scalars/::property_hops) for every kind except filenames,
# which is the one real (if narrowly scoped and read-only) filesystem
# access in this whole proc - never runs the command/query being
# completed.
#
# Always returns via `join` (a plain space-separated string), never a
# raw Tcl list value directly - a property-path candidate can itself
# start with an unbalanced "{" (see the -filter branch below), and a
# real Tcl list's own canonical string form backslash-escapes an
# unbalanced brace inside an element to stay re-parseable (harmless
# to Tcl itself, but a caller reading the result as plain text and
# splitting on whitespace would then see a literal, wrong leading
# backslash). `join`'s output has no such
# escaping (it's a flat concatenation, not a list's own string
# representation), so the plain-text contract stays exactly what every
# caller (this file's own tests, the GUI) actually relies on.
proc complete_command {line} {
    set tokens [regexp -all -inline {\S+} $line]
    set ends_with_space [expr {
        [string length $line] > 0 && [string is space [string index $line end]]
    }]

    if {[llength $tokens] == 0 || (!$ends_with_space && [llength $tokens] == 1)} {
        # Completing the command name itself - nothing typed yet, or
        # exactly one still-partial token with no trailing space.
        set partial [expr {[llength $tokens] == 0 ? "" : [lindex $tokens end]}]
        return [join [lsort [lsearch -all -inline -glob [dict keys $::command_help] "${partial}*"]]]
    }

    set partial [expr {$ends_with_space ? "" : [lindex $tokens end]}]
    # Every already-complete token on the line, i.e. every token except
    # the partial one currently being typed - all of $tokens when
    # $ends_with_space (nothing partial yet), otherwise all but the last.
    set complete_tokens [expr {$ends_with_space ? $tokens : [lrange $tokens 0 end-1]}]
    # $command_name is whichever command's own *arguments* the partial
    # token is currently completing - not always $tokens' own first
    # token: once a nested command's name has already been typed inside
    # "[...]" (e.g. `set t [get_terminals -f`), -flag/dot-path
    # completion below needs *that* command's own options, not the
    # outer one's. _innermost_command_start finds where the innermost
    # still-open bracket's own command name begins; with no bracket
    # open at all it's just index 0, the outer command, unchanged from
    # before this existed.
    set command_name [string trimleft \
        [lindex $complete_tokens [_innermost_command_start $complete_tokens]] "\["]

    # A command name can also start right after "[" - Tcl command
    # substitution nested inside another command's own argument, e.g.
    # `set t [get_` (the leading bracket glues onto whatever follows it
    # with no space, same as a -filter value's own leading brace
    # character below) or `set t [ get_` (whitespace after the bracket
    # makes it its own complete token instead). Either way this is the
    # start of a brand new
    # command, not a continuation of $command_name's own arguments, so
    # it gets its own top-level command-name completion, same as the
    # very first token of the whole line - checked before the -flag/
    # dot-path branches below, since those only make sense once we're
    # actually still inside $command_name's own argument list.
    set bracket_prefix ""
    set command_partial $partial
    while {[string index $command_partial 0] eq "\["} {
        append bracket_prefix "\["
        set command_partial [string range $command_partial 1 end]
    }
    set after_lone_bracket [expr {
        $bracket_prefix eq "" && [llength $complete_tokens] > 0
        && [lindex $complete_tokens end] eq "\["
    }]
    if {$bracket_prefix ne "" || $after_lone_bracket} {
        set matches [lsort [lsearch -all -inline -glob [dict keys $::command_help] "${command_partial}*"]]
        set candidates {}
        foreach match $matches {
            lappend candidates "${bracket_prefix}${match}"
        }
        return [join $candidates]
    }

    if {[string index $partial 0] eq "-"} {
        if {![dict exists $::command_help $command_name]} {
            return {}
        }
        set flags {}
        foreach opt [dict get $::command_help $command_name options] {
            lappend flags [lindex $opt 0]
        }
        return [join [lsort [lsearch -all -inline -glob $flags "${partial}*"]]]
    }

    # A command whose own current positional argument is a real
    # filesystem path (read_lef/read_def/source/dump_png - see
    # _file_positional_name's own comment for why this is a `type file`
    # metadata lookup rather than
    # a hardcoded command-name list) completes against the filesystem
    # instead of any of this proc's other completion kinds.
    if {[_file_positional_name $command_name] ne {}} {
        return [join [_filename_candidates $partial]]
    }

    # A dot-path can be completed in two different argument shapes:
    # get_properties/report_properties take one bare (each one always
    # its own whitespace-delimited token), while a get_<type> command's
    # own -filter expression embeds one or more inside a single braced
    # list argument, e.g. -filter {.direction == INPUT}. That opening
    # brace glues onto whatever follows it with no space (this
    # tokenizer only splits on whitespace), so the very first segment
    # arrives here as one token starting with a brace, not a dot -
    # strip any leading braces before checking for the dot both shapes
    # share, and remember them to re-prepend to every candidate, so a
    # candidate is still a full replacement for the actual token being
    # typed, braces included.
    set brace_prefix ""
    set dot_partial $partial
    while {[string index $dot_partial 0] eq "\{"} {
        append brace_prefix "\{"
        set dot_partial [string range $dot_partial 1 end]
    }

    if {[string index $dot_partial 0] eq "."} {
        set class_key {}
        if {$command_name in {get_properties report_properties}} {
            set class_key [_property_path_seed_class $complete_tokens]
        } elseif {[info exists ::get_command_class($command_name)]
                && [_partial_is_inside_filter_value $complete_tokens]} {
            set class_key $::get_command_class($command_name)
        }
        if {$class_key ne {}} {
            set candidates {}
            foreach candidate [_property_path_candidates $class_key $dot_partial] {
                lappend candidates "${brace_prefix}${candidate}"
            }
            return [join $candidates]
        }
    }

    return {}
}

# The index into complete_tokens where the innermost currently-open
# "[...]" command-substitution scope's own command name begins (the
# bracket character itself not included), for complete_command's own
# $command_name above - a nested command's own -flag/dot-path
# completion (e.g. `set t [get_terminals -f`) needs *its* options, not
# the outer command's. 0 (the very first token, i.e. the outer command
# itself) if no bracket is currently open.
#
# Scans char-by-char within each token, not just each token's first/
# last character, so a bracket that opens and/or closes mid-token (e.g.
# `[get_terminals]` fully self-contained in one token, or one appearing
# inside a -filter expression's own value) is still tracked correctly -
# every other part of complete_command already reasons at whole-token
# granularity, so this only needs to know *which token* a scope starts/
# ends in, not an exact character offset. A "[" glued to the front of
# the token it opens in (no space) makes that same token the new scope's
# own start; a "[" that's the very last character of its token (space
# before the next word) makes the *next* token the start instead -
# mirrors complete_command's own bracket_prefix/after_lone_bracket
# handling for a partial token that itself opens a new command.
proc _innermost_command_start {complete_tokens} {
    set stack {}
    set n [llength $complete_tokens]
    for {set i 0} {$i < $n} {incr i} {
        set token [lindex $complete_tokens $i]
        set chars [split $token {}]
        set clen [llength $chars]
        for {set j 0} {$j < $clen} {incr j} {
            set ch [lindex $chars $j]
            if {$ch eq "\["} {
                if {$j < $clen - 1} {
                    lappend stack $i
                } else {
                    lappend stack [expr {$i + 1}]
                }
            } elseif {$ch eq "\]" && [llength $stack] > 0} {
                set stack [lrange $stack 0 end-1]
            }
        }
    }
    if {[llength $stack] == 0} {
        return 0
    }
    return [lindex $stack end]
}

# Whether the partial token currently being completed is inside a
# `-filter <expr>` value, for complete_command's own get_<type> branch
# above - true iff the most recent already-typed `-`-prefixed token
# (scanning backward) is literally "-filter", not some other flag (whose
# own value we're still inside) or a filter-expression token that merely
# starts with "-" (e.g. a negative number literal - a rare, accepted
# miss: this degrades to "no completion offered", never a wrong one).
proc _partial_is_inside_filter_value {complete_tokens} {
    foreach token [lreverse $complete_tokens] {
        if {[string index $token 0] eq "-"} {
            return [expr {$token eq "-filter"}]
        }
    }
    return 0
}

# The dot-path completion seed for get_properties/report_properties -
# the most recent earlier token (scanning backward) matching a
# friendly-id token (kind:value), or "" if none does. get_<type>'s own
# -filter branch above needs no scan at all: ::get_command_class already
# names its class directly.
proc _property_path_seed_class {complete_tokens} {
    foreach token [lreverse $complete_tokens] {
        if {[regexp {^([a-z_]+):} $token whole_match prefix] && [info exists ::property_scalars($prefix)]} {
            return $prefix
        }
    }
    return {}
}

# Dot-hop property-path completion, given the class already known to
# start from (get_properties/report_properties's own friendly-id-token
# seed via _property_path_seed_class, or a get_<type> command's own
# class via ::get_command_class) and the .-prefixed path fragment
# currently being completed (e.g. ".terminal_port.na"). Follows each
# already-typed hop segment through ::property_hops one at a time - an
# unresolvable segment yields no candidates (an invalid path so far),
# matching resolve_property_path's own error behavior. Every returned
# candidate is the *full* path (resolved prefix + matched leaf/hop
# name), not just the trailing segment, so complete_command's "replace
# the last token" contract stays uniform.
proc _property_path_candidates {class_key partial} {
    # partial always starts with "." - drop it, then split on "." to get
    # every already-complete hop segment plus the final (possibly empty)
    # segment still being typed.
    set segments [split [string range $partial 1 end] "."]
    set final_segment [lindex $segments end]
    set hop_segments [lrange $segments 0 end-1]

    set resolved_prefix "."
    foreach hop $hop_segments {
        set next_key {}
        if {[info exists ::property_hops($class_key)]} {
            foreach pair $::property_hops($class_key) {
                lassign $pair hop_name target_key
                if {$hop_name eq $hop} {
                    set next_key $target_key
                    break
                }
            }
        }
        if {$next_key eq {}} {
            return {}
        }
        set class_key $next_key
        append resolved_prefix "${hop}."
    }

    set candidates {}
    if {[info exists ::property_scalars($class_key)]} {
        foreach name [lsearch -all -inline -glob $::property_scalars($class_key) "${final_segment}*"] {
            lappend candidates "${resolved_prefix}${name}"
        }
    }
    # A path may end on a hop to objects (giving their tokens); a hop to
    # values (a Rect, a WireSegment) only as its first segment, which
    # reads the object's own property table.
    if {[info exists ::property_hops($class_key)]} {
        foreach pair $::property_hops($class_key) {
            lassign $pair hop_name target_key
            if {[llength $hop_segments] > 0 && ![info exists ::property_scalars($target_key)]} {
                continue
            }
            if {[string match "${final_segment}*" $hop_name]} {
                lappend candidates "${resolved_prefix}${hop_name}"
            }
        }
    }
    return [lsort $candidates]
}

# complete_command's own filename-completion hook - the name (without its
# angle brackets) of $command_name's own
# positional argument, if it has exactly one registered positional
# (`<name>`) option - flags like read_lef's own `-library` don't count -
# and its type is "file"; {} otherwise (not registered at all, no positional
# argument, or a positional whose type isn't "file"). "file" is a plain
# free-form label like every other `type` value here (str/bool/flag/
# token...) - nothing else in this file switches on it, so introducing
# it doesn't touch man/generate_command_docs, only this lookup.
#
# Checking "does this command have exactly one positional, and is *it*
# file-typed" (not "which specific positional index is being typed") is
# enough for every command wired into this so far (read_lef/read_def/
# source/dump_png each take exactly one positional argument) - a future
# command with more than one positional, only some of them file-typed,
# would need a real index-aware lookup instead of this presence check.
proc _file_positional_name {command_name} {
    if {![dict exists $::command_help $command_name]} {
        return {}
    }
    set positionals {}
    foreach option [dict get $::command_help $command_name options] {
        if {[string index [lindex $option 0] 0] eq "<"} {
            lappend positionals $option
        }
    }
    if {[llength $positionals] != 1} {
        return {}
    }
    lassign [lindex $positionals 0] name meta
    if {[dict get $meta type] ne "file"} {
        return {}
    }
    return [string trim $name "<>"]
}

# Filesystem-glob-based candidates for a file-path argument's own
# partial token - every candidate is
# still a *full* replacement for `partial` (complete_command's own
# contract, see its own doc comment), so this reconstructs each match's
# full path text itself rather than returning bare filenames, and a
# directory match gets its own trailing "/" appended (same convention a
# real shell's filename completion uses) so a caller can keep tabbing
# deeper without retyping the separator.
#
# `partial` ending in "/" (the user already named a directory and typed
# the separator) lists *that* directory's own contents, not siblings
# matching it as a prefix - `file dirname`/`file tail` alone can't tell
# these two cases apart (both normalize away a trailing slash, e.g.
# `file tail foo/` is "foo", identical to `file tail foo`), so the
# trailing slash is checked and stripped explicitly first.
proc _filename_candidates {partial} {
    set has_trailing_slash [expr {
        [string length $partial] > 0 && [string index $partial end] eq "/"
    }]
    set trimmed [expr {$has_trailing_slash ? [string range $partial 0 end-1] : $partial}]

    if {$has_trailing_slash} {
        set search_dir [expr {$trimmed eq {} ? "/" : $trimmed}]
        set dir_prefix $partial
        set prefix ""
    } else {
        set has_dir [expr {[string first "/" $trimmed] >= 0}]
        if {$has_dir} {
            set search_dir [file dirname $trimmed]
            set dir_prefix "${search_dir}/"
        } else {
            set search_dir "."
            set dir_prefix ""
        }
        set prefix [file tail $trimmed]
    }

    set entries [lsort [glob -nocomplain -tails -directory $search_dir -- "${prefix}*"]]
    set candidates {}
    foreach entry $entries {
        set candidate "${dir_prefix}${entry}"
        if {[file isdirectory [file join $search_dir $entry]]} {
            append candidate "/"
        }
        lappend candidates $candidate
    }
    return $candidates
}

# `text` with every purpose list in it (as the purpose commands' help
# writes them) cut to core's purposes, leaving out the ones extensions add
# (::le_extension_purposes, from the generated procs).
proc _le_core_purposes_only {text} {
    if {![info exists ::le_extension_purposes] || [llength $::le_extension_purposes] == 0} {
        return $text
    }
    set core [lmap p $::_le_purpose_labels {expr {$p in $::le_extension_purposes ? [continue] : $p}}]
    set core_hidden [lmap p $::_le_purposes_hidden_by_default {expr {$p in $::le_extension_purposes ? [continue] : $p}}]
    return [string map [list \
        [lsort $::_le_purpose_labels] [lsort $core] \
        [join $::_le_purpose_labels {, }] [join $core {, }] \
        [_le_english_list $::_le_purposes_hidden_by_default] [_le_english_list $core_hidden]] $text]
}

# One command's entry in the reference: its heading, usage, description
# and options table, without what extensions add to it (their options, and
# their place in the usage line, and their purposes).
proc _le_command_doc {name info} {
    set options {}
    set usage [dict get $info usage]
    foreach opt [dict get $info options] {
        lassign $opt flag meta
        if {[dict exists $meta extension]} {
            regsub -all [string cat {\s*\[?} $flag { <[^>]*>\]?}] $usage {} usage
        } elseif {$flag ne "-help"} {
            lappend options $opt
        }
    }
    set lines [list "### $name" "" "`[_usage_syntax $usage]`" "" [_le_core_purposes_only [dict get $info description]]]
    if {[llength $options] > 0} {
        lappend lines "" "| Flag | Type | Required | Description |" "| --- | --- | --- | --- |"
        foreach opt $options {
            lassign $opt flag meta
            set required [expr {[dict get $meta required] ? "yes" : "no"}]
            lappend lines "| \`$flag\` | \`[dict get $meta type]\` | $required | [_le_core_purposes_only [dict get $meta description]] |"
        }
    }
    lappend lines ""
    return $lines
}

# The reference's sections, in order (schema.py's TCL_CATEGORIES).
set ::command_reference_sections {Technology Abstract Layout Schematic Liberty GUI Settings General}

# `generate_command_docs ?path?` - one Markdown string covering every
# registered core command (usage/description/options table), section by
# section and in name order within each - not the ones an extension adds;
# if `path` is non-empty, also writes it there. Always returns the full
# text either way. See backend's generate-tcl-docs skill for the
# recipe that regenerates docs/TCL_COMMANDS.md from this.
proc generate_command_docs {{path {}}} {
    set lines {}
    # User-facing: a short intro, no
    # -help row per command (every command has one), and the "generated"
    # note as an HTML comment so it doesn't render.
    lappend lines "<!-- Generated by generate_command_docs (le_tcl_procs.tcl) - edit the command help there, not this file. -->"
    lappend lines ""
    lappend lines "# TCL Command Reference"
    lappend lines ""
    lappend lines "Every Tcl command le_shell provides. Objects are named by tokens such as `layer:M1`, `terminal:A` or `shape:12` - what the `get_` commands return and every other command accepts. Every command also takes `-help`, which returns its usage; `help <pattern>` lists matching commands and `man <command>` shows one in full. All lengths and coordinates - including points `{x y}`, rectangles and `-filter` comparisons - are in microns (`um`), and areas in square microns (`um2`)."
    lappend lines ""
    lappend lines "A command that raises an error changes nothing: everything it did is rolled back. A script, loop or proc of your own stops at that command and keeps what ran before it, so you can look at the database as it was just before the failure. Each line typed at the console is one undo step."
    lappend lines ""
    lappend lines "A `-filter` expression compares an object's properties: `.name =~ M* && .layer.name != M1`, with `==`, `!=`, `<`, `<=`, `>`, `>=`, `=~` (a glob), `&&`, `||`, `!` and parentheses; `{}` is the empty string. A path hops through references and lists (`.shapes.layer.name`), and through a list it holds if any element matches. A bool field compares with `true` or `false`, or stands alone: `.is_special` means `.is_special == true`, and `!.is_special` the opposite (through a list, that no element's is set). An optional field that isn't set reads as `{}`: it equals only `{}` (`.load == {}`), so `!=` any value matches it and `<`/`>` never do."
    lappend lines ""
    # Each section's commands; one without a section (help_test keeps there
    # being none) goes under the last.
    set by_section [dict create]
    foreach name [lsort [dict keys $::command_help]] {
        set info [dict get $::command_help $name]
        if {[dict exists $info extension]} {
            continue
        }
        set section [expr {[dict exists $info category] ? [dict get $info category] : [lindex $::command_reference_sections end]}]
        dict lappend by_section $section $name
    }
    lappend lines "## Contents"
    lappend lines ""
    foreach section $::command_reference_sections {
        if {[dict exists $by_section $section]} {
            lappend lines "- \[$section\](#[string tolower $section]) ([llength [dict get $by_section $section]] commands)"
        }
    }
    lappend lines ""
    foreach section $::command_reference_sections {
        if {![dict exists $by_section $section]} {
            continue
        }
        lappend lines "## $section"
        lappend lines ""
        lappend lines [join [lmap name [dict get $by_section $section] {string cat "\[`$name`\](#$name)"}] ", "]
        lappend lines ""
        foreach name [dict get $by_section $section] {
            lappend lines {*}[_le_command_doc $name [dict get $::command_help $name]]
        }
    }
    set text [join $lines "\n"]
    if {$path ne {}} {
        set fh [open $path w]
        puts $fh $text
        close $fh
    }
    return $text
}

# --- undo/redo/command_history - the raw undo_command/
# redo_command/command_history_count/command_history_at shim functions
# (le_tcl_shim.hpp) are named with a suffix specifically so these procs
# can be the real `undo`/`redo`/`command_history` Tcl commands without
# shadowing (and thereby recursing into) the shim's own SWIG-bound ones. ---

proc undo {args} {
    _return_usage_if_help undo $args
    set result [undo_command]
    if {$result < 0} {
        error "undo: some steps could not be applied - see the log"
    }
    return [expr {$result ? "true" : "false"}]
}
register_command_help undo \
    "undo \[-help\] - Undoes the most recently recorded command or edit" \
    "Undoes the last change - a typed command or a GUI edit such as a Move. Returns true if something was undone, false if there was nothing to undo. An error if some of its steps could not be applied (it still counts as undone)." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc redo {args} {
    _return_usage_if_help redo $args
    set result [redo_command]
    if {$result < 0} {
        error "redo: some steps could not be applied - see the log"
    }
    return [expr {$result ? "true" : "false"}]
}
register_command_help redo \
    "redo \[-help\] - Redoes the most recently undone command or edit" \
    "Redoes the last undone change. Returns true if something was redone, false otherwise. An error if some of its steps could not be applied (it still counts as redone)." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc command_history {args} {
    _return_usage_if_help command_history $args
    set count [command_history_count]
    set lines {}
    for {set i 0} {$i < $count} {incr i} {
        lappend lines "$i: [command_history_at $i]"
    }
    return [join $lines "\n"]
}
register_command_help command_history \
    "command_history \[-help\] - Lists every typed command, in order" \
    "Lists this session's typed commands, numbered, in the order they were entered - including ones that failed. Up/Down at the prompt recall them." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# Real Tcl core `history` (autoloaded from $tcl_library/history.tcl) stays
# installed (nothing renames/removes it - unlike `source` above, nothing
# else here depends on calling it with alternate args) but is never
# actually useful in this shell: it only records anything via its own
# `history add`, which Tcl_Main's interactive loop calls after every typed
# line - this shell's own run_interactive (le_shell.cpp) doesn't use
# Tcl_Main at all, so that never fires, and a user typing plain `history`
# out of habit gets a permanently empty listing instead of an error.
# Redefined as a thin alias for command_history - this shell's own real
# recall log - instead, since that's what a user typing `history` actually
# wants here.
proc history {args} {
    _return_usage_if_help history $args
    return [command_history {*}$args]
}
register_command_help history \
    "history \[-help\] - Alias for command_history - lists every typed command, in order" \
    "Same as command_history." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_viewport_size {args} {
    _return_usage_if_help set_viewport_size $args
    array set opts [_parse_options set_viewport_size {-width {} -height {}} $args]
    if {$opts(-width) eq {} || $opts(-height) eq {}} {
        error "set_viewport_size: -width and -height are required"
    }
    return [set_viewport_size_cmd $opts(-width) $opts(-height)]
}
register_command_help set_viewport_size \
    "set_viewport_size -width <int> -height <int> \[-help\] - Sets the render viewport's pixel size" \
    "Sets the size in pixels of the rendered view - what dump_png writes and what zoom_area fits to. The GUI sets this itself as its window resizes." \
    {
        {-width {type int required 1 description {Viewport width, in pixels}}}
        {-height {type int required 1 description {Viewport height, in pixels}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- Current view ---

# Selects `name`'s Design as this session's current view - every
# subsequent get_terminals/get_obstructions/get_terminal_ports/get_shapes
# call (whose default scope, absent an explicit -of, derives from
# current_abstract - see codegen/codegen/tcl_scope.py's own module
# docstring) is scoped to its Abstract, since a script's "give me the
# terminals" means "in the view I have open", not "across every open
# Library/Design". Also moves the GUI's current view the same way, via
# the same API the GUI's own design-selection path calls into -
# selecting a Design means the same thing regardless of which side asked
# (see le_set_current_design_abstract_by_id's own comment in api.cpp).
# `-view` picks the Abstract (default) or Layout view.
proc open_design {name args} {
    # A bare `open_design -help` binds "-help" to $name.
    _return_usage_if_help open_design [list $name {*}$args]
    array set opts [_parse_options open_design {-view abstract} $args]
    if {$opts(-view) ni {abstract layout schematic}} {
        error "open_design: -view $opts(-view) is not supported - expected \"abstract\", \"layout\" or \"schematic\""
    }
    set design_id [design_by_name $name]
    if {$design_id == $::kInvalidId} {
        error "open_design: no such design \"$name\""
    }
    # Only one view is ever "open" at a time (mutually exclusive) -
    # set_current_design_abstract_cmd (Abstract) and set_current_design_layout_cmd
    # (Layout) each deactivate the other's own current-instance tracker
    # as a side effect - see their own api.cpp comments.
    if {$opts(-view) eq "schematic"} {
        # In a window of its own: the design view stays as it is.
        if {[open_schematic_cmd $design_id] != 0} {
            error "open_design: failed to open design \"$name\": [last_error_cmd]"
        }
    } elseif {$opts(-view) eq "abstract"} {
        if {[set_current_design_abstract_cmd $design_id] != 0} {
            error "open_design: failed to select design \"$name\": [last_error_cmd]"
        }
    } else {
        if {[set_current_design_layout_cmd $design_id] != 0} {
            error "open_design: failed to select design \"$name\": [last_error_cmd]"
        }
    }
    #
    # design:<name>, not the raw design_id, for consistency with the
    # friendly-id convention - the caller already has
    # `name` literally, so this costs nothing to derive.
    return "design:$name"
}
register_command_help open_design \
    "open_design <name> \[-view abstract|layout|schematic\] \[-help\] - Selects <name>'s Design as this session's current view" \
    "Opens the design <name> as the current view - its abstract (the default) or its layout; or shows its schematic in the schematic view, and makes it the current one. A design's name is unique only within its library: when several libraries have one of that name, give it as <library>/<name>. Commands with an -of flag search the current view when it's omitted." \
    {
        {<name> {type str required 1 description {Name of the Design to open, or <library>/<name> if several libraries have one}}}
        {-view {type str required 0 description {"abstract" (the default), "layout" or "schematic"}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- zoom (backed by zoom_cmd/le_zoom) ---
proc zoom {args} {
    _return_usage_if_help zoom $args
    array set opts [_parse_options zoom {-factor {}} $args]
    if {$opts(-factor) eq ""} {
        error "zoom: -factor is required"
    }
    zoom_cmd $opts(-factor)
    return ""
}
register_command_help zoom \
    "zoom -factor <double> \[-help\] - Zooms the current view in or out, anchored at the viewport center" \
    "Zooms the current view in (positive -factor) or out (negative) about its center: the new scale is the old one times (1 + factor). The GUI's zoom keys step by 0.3." \
    {
        {-factor {type double required 1 description {Zoom step - e.g. 0.3 zooms in 30%, -0.3 zooms out}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- zoom_area (backed by zoom_area_cmd -> le_fit_rect) ---
proc zoom_area {rect args} {
    _return_usage_if_help zoom_area [list $rect {*}$args]
    # Same {{llx lly} {urx ury}} Rect form every generated -bbox/-rects
    # flag and shape_bbox's own result use.
    if {[llength $rect] != 2 || [llength [lindex $rect 0]] != 2 || [llength [lindex $rect 1]] != 2} {
        error "zoom_area: rect must be {{llx lly} {urx ury}}, got \"$rect\""
    }
    array set opts [_parse_options zoom_area {-padding 0} $args]
    lassign [concat {*}$rect] llx lly urx ury
    zoom_area_cmd $llx $lly $urx $ury $opts(-padding)
    return ""
}
register_command_help zoom_area \
    "zoom_area {{llx lly} {urx ury}} \[-padding <int>\] \[-help\] - Fits the viewport's pan/scale to a micron-space rectangle" \
    "Fits the view to the rectangle {{llx lly} {urx ury}}, in microns, keeping its aspect ratio, with -padding pixels of margin. Takes the rectangle shape_bbox returns, so zoom_area \[shape_bbox ...\] works." \
    {
        {<rect> {type Rect required 1 description {{{llx lly} {urx ury}}, in microns}}}
        {-padding {type int required 0 description {Margin in pixels on every side - 0 by default}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- layer visibility (backed by set_layer_visible_cmd/get_layer_visible_cmd
# -> le_set_layer_name_visible/le_is_layer_name_visible) ---
proc set_layer_visible { layer_name args } {
    _return_usage_if_help set_layer_visible [list $layer_name {*}$args]
    if {[llength $args] != 1} {
        error "set_layer_visible: expected exactly 2 arguments (layer_name, visible), got [expr {1 + [llength $args]}]"
    }
    set_layer_visible_cmd $layer_name [lindex $args 0]
    return ""
}
register_command_help set_layer_visible \
    "set_layer_visible <layer_name> <visible> \[-help\] - Sets a layer row's own visibility" \
    "Shows or hides everything on the layer <layer_name> - its pins, obstructions, routes, tracks and so on. Layers are visible by default." \
    {
        {<layer_name> {type str required 1 description {Layer name, e.g. "M1"}}}
        {<visible> {type bool required 1 description {true to show, false to hide}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_layer_visible { layer_name } {
    _return_usage_if_help get_layer_visible [list $layer_name]
    return [get_layer_visible_cmd $layer_name]
}
register_command_help get_layer_visible \
    "get_layer_visible <layer_name> \[-help\] - Returns a layer row's own current visibility" \
    "Returns true if the layer <layer_name> is visible, false if it's hidden. An unknown layer reads as visible." \
    {
        {<layer_name> {type str required 1 description {Layer name, e.g. "M1"}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_layer_selectable { layer_name args } {
    _return_usage_if_help set_layer_selectable [list $layer_name {*}$args]
    if {[llength $args] != 1} {
        error "set_layer_selectable: expected exactly 2 arguments (layer_name, selectable), got [expr {1 + [llength $args]}]"
    }
    set_layer_selectable_cmd $layer_name [lindex $args 0]
    return ""
}
register_command_help set_layer_selectable \
    "set_layer_selectable <layer_name> <selectable> \[-help\] - Sets a layer row's own selectability" \
    "Sets whether shapes on the layer <layer_name> can be selected. Layers are selectable by default." \
    {
        {<layer_name> {type str required 1 description {Layer name, e.g. "M1"}}}
        {<selectable> {type bool required 1 description {true to allow selecting, false to prevent it}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_layer_selectable { layer_name } {
    _return_usage_if_help get_layer_selectable [list $layer_name]
    return [get_layer_selectable_cmd $layer_name]
}
register_command_help get_layer_selectable \
    "get_layer_selectable <layer_name> \[-help\] - Returns a layer row's own current selectability" \
    "Returns true if shapes on the layer <layer_name> can be selected, false otherwise." \
    {
        {<layer_name> {type str required 1 description {Layer name, e.g. "M1"}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- purpose visibility/selectability (backed by set_purpose_visible_cmd/
# get_purpose_visible_cmd/set_purpose_selectable_cmd/
# get_purpose_selectable_cmd -> le_set_purpose_visible/le_is_purpose_visible/
# le_set_purpose_selectable/le_is_purpose_selectable). A purpose is the
# other axis from a layer row - see set_layer_visible's own comment - one
# column (e.g. just a layer's own OBSTRUCTION shapes) rather than a whole
# row. Takes a label (e.g. obstruction), not le_purpose_at's raw ordinal:
# ::purpose_names maps each label to its ordinal, built from the generated
# purpose registry (schema.py's `purposes`).
array set ::purpose_names {}
set ::_le_purpose_labels {}
set ::_le_purposes_hidden_by_default {}
for {set _le_i 0} {$_le_i < [purpose_kind_count_cmd]} {incr _le_i} {
    set _le_label [purpose_name_cmd $_le_i]
    set ::purpose_names($_le_label) $_le_i
    lappend ::_le_purpose_labels $_le_label
    if {![purpose_visible_by_default_cmd $_le_i]} {
        lappend ::_le_purposes_hidden_by_default $_le_label
    }
}
unset _le_i _le_label

# "a, b and c".
proc _le_english_list {items} {
    if {[llength $items] < 2} {
        return [join $items]
    }
    return "[join [lrange $items 0 end-1] {, }] and [lindex $items end]"
}

proc _resolve_purpose_name {command purpose} {
    if {![info exists ::purpose_names($purpose)]} {
        error "$command: unknown purpose \"$purpose\" - expected one of [lsort [array names ::purpose_names]]"
    }
    return $::purpose_names($purpose)
}

proc set_purpose_visible { purpose args } {
    _return_usage_if_help set_purpose_visible [list $purpose {*}$args]
    if {[llength $args] != 1} {
        error "set_purpose_visible: expected exactly 2 arguments (purpose, visible), got [expr {1 + [llength $args]}]"
    }
    set_purpose_visible_cmd [_resolve_purpose_name set_purpose_visible $purpose] [lindex $args 0]
    return ""
}
register_command_help set_purpose_visible \
    "set_purpose_visible <purpose> <visible> \[-help\] - Sets one purpose column's own visibility" \
    "Shows or hides one purpose - e.g. obstructions - across every layer. <purpose> is one of: [lsort $::_le_purpose_labels]. Everything is visible by default except [_le_english_list $::_le_purposes_hidden_by_default]." \
    "
        {<purpose> {type str required 1 description {One of [join $::_le_purpose_labels {, }]}}}
        {<visible> {type bool required 1 description {true to show, false to hide}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    "

proc get_purpose_visible { purpose } {
    _return_usage_if_help get_purpose_visible [list $purpose]
    return [get_purpose_visible_cmd [_resolve_purpose_name get_purpose_visible $purpose]]
}
register_command_help get_purpose_visible \
    "get_purpose_visible <purpose> \[-help\] - Returns one purpose column's own current visibility" \
    "Returns true if the purpose <purpose> is visible, false if it's hidden - see set_purpose_visible." \
    "
        {<purpose> {type str required 1 description {One of [join $::_le_purpose_labels {, }]}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    "

proc set_purpose_selectable { purpose args } {
    _return_usage_if_help set_purpose_selectable [list $purpose {*}$args]
    if {[llength $args] != 1} {
        error "set_purpose_selectable: expected exactly 2 arguments (purpose, selectable), got [expr {1 + [llength $args]}]"
    }
    set_purpose_selectable_cmd [_resolve_purpose_name set_purpose_selectable $purpose] [lindex $args 0]
    return ""
}
register_command_help set_purpose_selectable \
    "set_purpose_selectable <purpose> <selectable> \[-help\] - Sets one purpose column's own selectability" \
    "Sets whether shapes of one purpose - e.g. obstructions - can be selected, across every layer. A purpose with nothing selectable on it, such as boundary, stays unselectable. See set_purpose_visible for the purposes." \
    "
        {<purpose> {type str required 1 description {One of [join $::_le_purpose_labels {, }]}}}
        {<selectable> {type bool required 1 description {true to allow selecting, false to prevent it}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    "

proc get_purpose_selectable { purpose } {
    _return_usage_if_help get_purpose_selectable [list $purpose]
    return [get_purpose_selectable_cmd [_resolve_purpose_name get_purpose_selectable $purpose]]
}
register_command_help get_purpose_selectable \
    "get_purpose_selectable <purpose> \[-help\] - Returns one purpose column's own current selectability" \
    "Returns true if shapes of the purpose <purpose> can be selected, false otherwise." \
    "
        {<purpose> {type str required 1 description {One of [join $::_le_purpose_labels {, }]}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    "

# --- Placement and route value filters (backed by
# set_object_filter_visible_cmd/get_object_filter_visible_cmd/
# set_object_filter_selectable_cmd/get_object_filter_selectable_cmd ->
# le_*_object_filter_value_*). Values match case-insensitively.

# Defines set_/get_<noun>_visible and set_/get_<noun>_selectable for one
# LeObjectFilter. <arg> names the value argument; <objects> is what a value
# selects, with "<arg>" in it (e.g. "routes whose DEF USE is <use>");
# <hides> what hiding them hides; <value_help> the argument's description.
proc _le_define_object_filter_commands {filter noun arg objects hides value_help} {
    set label [string map {_ " "} $noun]
    foreach {axis state verb} {visible {true to show, false to hide} visibility selectable {true to allow selecting, false to prevent it} selectability} {
        set set_name set_${noun}_${axis}
        set get_name get_${noun}_${axis}
        proc $set_name [list $arg args] [string map [list @SET@ $set_name @ARG@ $arg @AXIS@ $axis @LABEL@ $label @VERB@ $verb @FILTER@ $filter] {
            _return_usage_if_help @SET@ [list $@ARG@ {*}$args]
            if {[llength $args] != 1} {
                error "@SET@: expected exactly 2 arguments (@ARG@, @AXIS@), got [expr {1 + [llength $args]}]"
            }
            set_object_filter_@AXIS@_cmd @FILTER@ $@ARG@ [lindex $args 0]
            return ""
        }]
        proc $get_name [list $arg] [string map [list @GET@ $get_name @ARG@ $arg @AXIS@ $axis @LABEL@ $label @VERB@ $verb @FILTER@ $filter] {
            _return_usage_if_help @GET@ [list $@ARG@]
            return [get_object_filter_@AXIS@_cmd @FILTER@ $@ARG@]
        }]
        if {$axis eq "visible"} {
            set set_description "Shows or hides $objects - $hides. Everything is visible by default."
            set get_description "Returns true if $objects are visible, false otherwise - see $set_name."
        } else {
            set set_description "Sets whether $objects can be selected. Everything is selectable by default."
            set get_description "Returns true if $objects can be selected, false otherwise - see $set_name."
        }
        register_command_help $set_name "$set_name <$arg> <$axis> \[-help\] - Sets one $label's $verb" $set_description [list \
            [list <$arg> [list type str required 1 description $value_help]] \
            [list <$axis> [list type bool required 1 description $state]] \
            {-help {type flag required 0 description {Show this usage message and return immediately}}}]
        register_command_help $get_name "$get_name <$arg> \[-help\] - Returns one $label's $verb" $get_description [list \
            [list <$arg> [list type str required 1 description $value_help]] \
            {-help {type flag required 0 description {Show this usage message and return immediately}}}]
    }
}

# The second argument is an LeObjectFilter.
_le_define_object_filter_commands 0 placement_type type \
    "placements whose type (the placed cell's LEF MACRO CLASS) is <type>" \
    "their outline, name and content" \
    {Placement type - the placed cell's LEF MACRO CLASS, e.g. CORE, "CORE SPACER", PAD, "ENDCAP PRE", or UNSET}
_le_define_object_filter_commands 1 route_use use \
    "routes whose DEF USE is <use>" \
    "their shapes and vias" \
    {Route use (DEF USE), e.g. SIGNAL, POWER, GROUND or CLOCK - a route with no USE is SIGNAL}
_le_define_object_filter_commands 2 placement_status status \
    "placements whose DEF status is <status>" \
    "their outline, name and content" \
    {Placement status: UNPLACED, PLACED, FIXED, COVER or SOFTFIXED}
_le_define_object_filter_commands 3 routing_status status \
    "route wiring whose DEF status is <status>" \
    "its shapes and vias" \
    {Routing status: ROUTED, FIXED, COVER, NOSHIELD or SHIELD - wiring with no status is ROUTED}
_le_define_object_filter_commands 4 route_shape shape \
    "special-net wiring whose DEF SHAPE is <shape>" \
    "its shapes and vias" \
    {Route shape (DEF SPECIALNETS SHAPE), e.g. RING, STRIPE, FOLLOWPIN or COREWIRE, or UNSET for wiring with none}

# --- mode (backed by set_mode_cmd/get_mode_cmd for the core modes and
# set_extension_mode_cmd/get_extension_mode_cmd for extensions' modes).
# Takes/returns a friendly keyword, not InteractionMode's raw ordinal -
# mirrors open_design's own -view abstract|layout keyword style. An
# extension's mode is its registered name (le::ext::Registry::add_mode).
array set ::mode_names {select 0 edit 1 ruler 2}
array set ::mode_names_reverse {0 select 1 edit 2 ruler}

proc set_mode { mode } {
    _return_usage_if_help set_mode [list $mode]
    if {[info exists ::mode_names($mode)]} {
        set_mode_cmd $::mode_names($mode)
        return ""
    }
    if {[set_extension_mode_cmd $mode] != 0} {
        error "set_mode: unknown mode \"$mode\" - expected one of [join [concat [lsort [array names ::mode_names]] [extension_modes_cmd]] {, }]"
    }
    return ""
}
register_command_help set_mode \
    "set_mode <mode> \[-help\] - Switches the current interaction mode" \
    "Switches the interaction mode: select (the default), edit, ruler, or a mode an extension adds. Select and edit both select objects; only edit has the tools that change them. The GUI's s/e/r keys and mode buttons do the same." \
    {
        {<mode> {type str required 1 description {One of select, edit, ruler, or an extension's mode}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_mode {args} {
    _return_usage_if_help get_mode $args
    set mode [get_mode_cmd]
    if {[info exists ::mode_names_reverse($mode)]} {
        return $::mode_names_reverse($mode)
    }
    return [get_extension_mode_cmd]
}
register_command_help get_mode \
    "get_mode \[-help\] - Returns the current interaction mode" \
    "Returns the interaction mode: select, edit, ruler, or the name of an extension's mode." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- rulers/selection/move (backed by clear_rulers_cmd/deselect_all_cmd/
# arm_move_cmd -> le_clear_rulers/le_deselect_all/le_arm_move) ---

proc clear_rulers {args} {
    _return_usage_if_help clear_rulers $args
    clear_rulers_cmd
    return ""
}
register_command_help clear_rulers \
    "clear_rulers \[-help\] - Removes every ruler, finished or not" \
    "Removes every ruler, finished or not." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc deselect_all {args} {
    _return_usage_if_help deselect_all $args
    deselect_all_cmd
    return ""
}
register_command_help deselect_all \
    "deselect_all \[-help\] - Clears the current selection" \
    "Clears the current selection." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# get_selection/select, the script-driven counterpart to
# select_all/deselect_all/a real mouse click. Only
# shape:/wire:/row:/placement:/region: and instance:/net:/pin:/port: tokens
# and those of classes drawn
# through a Render declaration (an extension's, such as hello_marker:) are
# meaningful (the kinds WriteView::select takes) - selecting a shape: or
# wire: token selects every one of its pieces, not one piece,
# since piece-level granularity has no meaning outside a real mouse
# hit-test.
proc get_selection {args} {
    _return_usage_if_help get_selection $args
    # One token per object, in selection order: several selected pieces
    # of one shape or wire are still one token.
    set result {}
    set seen [dict create]
    set count [selection_count_cmd]
    for {set i 0} {$i < $count} {incr i} {
        set token [get_selection_at_cmd $i]
        if {$token ne {} && ![dict exists $seen $token]} {
            dict set seen $token 1
            lappend result $token
        }
    }
    return $result
}
register_command_help get_selection \
    "get_selection \[-help\] - Returns the current selection as a list of tokens" \
    "Returns the selection as a list of tokens (shape:, wire:, row:, placement:, region:, instance:, net:, pin:, port:, or an extension object's such as hello_marker:), each object once - the form select accepts. Netlist objects selected in another schematic than the current one are left out, as their names don't hold there." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc select {args} {
    _return_usage_if_help select $args
    if {[llength $args] < 1} {
        error "select: expected at least one <token>, got \"$args\""
    }
    # Each argument is a token or a list of them, so a get_<type> result
    # can be passed as one argument. An empty list selects nothing.
    foreach arg $args {
        foreach token [_token_list $arg] {
            set status [select_cmd $token]
            if {$status == 2} {
                error "select: unrecognized token \"$token\" (expected a shape:/wire:/route:/physical_port:/row:/placement:/region:/instance:/net:/pin:/port: token, or an extension object's drawn in the layout)"
            } elseif {$status != 0} {
                error "select: failed to select \"$token\": [last_error_cmd]"
            }
        }
    }
    return ""
}
register_command_help select \
    "select <tokens> \[-help\] - Adds the given objects to the current selection" \
    "Adds each token to the selection, keeping what's already selected (use deselect_all first to replace it). Each argument is a token or a list of them, such as a get_ command's result; an empty list selects nothing. A shape: or wire: token selects all of its rects, polygons, paths and vias, and a route: or physical_port: token those of every Shape and Wire it owns; a row:, placement: or region: token, or that of an extension object drawn in the layout (such as hello_marker:), selects the whole object. An instance:, net:, pin: or port: token selects what the schematic view shows of it." \
    {
        {<tokens> {type token... required 1 description {One or more shape:/wire:/route:/physical_port:/row:/placement:/region:/instance:/net:/pin:/port: or extension object tokens, or lists of them (e.g. [get_wires -of route:N1])}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- The schematic view ---

proc schematic_show {args} {
    _return_usage_if_help schematic_show $args
    set opts [_parse_options schematic_show {} $args {-all -add} positional]
    if {([llength $positional] == 1) == [dict get $opts -all]} {
        error "schematic_show: expected one list of objects, or -all"
    }
    if {[schematic_show_cmd [_token_list [lindex $positional 0]] [dict get $opts -all] [dict get $opts -add]] != 0} {
        error [last_error_cmd]
    }
    return ""
}
register_command_help schematic_show \
    "schematic_show <objects> \[-all\] \[-add\] \[-help\] - Shows objects of the current schematic in the schematic view" \
    "Shows the given instances and ports, the cells of the given pins, and all cells and ports on the given nets, with the wires between them. An instance inside a block opens the block. Replaces what the view shows, unless -add is given. An empty list with -add changes nothing. The view isn't part of the database: it is not undone, and not saved." \
    {
        {<objects> {type token... required 0 description {A list of instance:, port:, pin: or net: tokens, e.g. [get_instances u1*]}}}
        {-all {type flag required 0 description {Show all instances and ports of the current schematic, its blocks closed}}}
        {-add {type flag required 0 description {Keep what the view shows already}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc schematic_show_path {args} {
    _return_usage_if_help schematic_show_path $args
    set opts [_parse_options schematic_show_path {} $args {-add} positional]
    if {[llength $positional] != 1} {
        error "schematic_show_path: expected one list of pins and ports, got \"$positional\""
    }
    if {[schematic_show_path_cmd [_token_list [lindex $positional 0]] [dict get $opts -add]] != 0} {
        error [last_error_cmd]
    }
    return ""
}
register_command_help schematic_show_path \
    "schematic_show_path <pins> \[-add\] \[-help\] - Shows a path, such as a timing path, in one row of the schematic view" \
    "Shows the cells and ports of a path of the current schematic. Its cells are in one row from start to end, and its wires red. The pins are in order: the pin a cell is entered by, the one it is left by, and so on. Cells inside blocks are shown in their opened blocks, one row in each. Replaces what the view shows, unless -add is given; the view has one path at a time." \
    {
        {<pins> {type token... required 1 description {The path's pin: and port: tokens in order, e.g. {pin:r0/CK pin:r0/Q pin:u1/A pin:u1/Z pin:r1/D}}}}
        {-add {type flag required 0 description {Keep what the view shows already}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc schematic_show_clock {args} {
    _return_usage_if_help schematic_show_clock $args
    set opts [_parse_options schematic_show_clock {-through {}} $args {-each -add} positional]
    if {[llength $positional] != 1 || [lindex $positional 0] eq {}} {
        error "schematic_show_clock: expected the clock's source, got \"$positional\""
    }
    if {[schematic_show_clock_cmd [_token_list [lindex $positional 0]] [_token_list [dict get $opts -through]] \
             [expr {![dict get $opts -each]}] [dict get $opts -add]] != 0} {
        error [last_error_cmd]
    }
    return ""
}
register_command_help schematic_show_clock \
    "schematic_show_clock <sources> \[-through <designs>\] \[-each\] \[-add\] \[-help\] - Shows a clock network in the schematic view" \
    "Shows what the given nets, pins or ports of the current schematic drive, across its hierarchy: on through every cell with a single input, such as a buffer or an inverter, and through clock gates that read_liberty knows, up to the first other cells, such as registers. Cells of one design at the end of one net are one symbol, with their number. Replaces what the view shows, unless -add is given." \
    {
        {<sources> {type token... required 1 description {The port:, pin: or net: tokens the clock starts at, e.g. port:clk}}}
        {-through {type token... required 0 description {design: tokens of cells with several inputs to go on through, such as clock gates}}}
        {-each {type flag required 0 description {Show each register as a symbol of its own}}}
        {-add {type flag required 0 description {Keep what the view shows already}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc _schematic_show_fan {command fanin arguments} {
    set opts [_parse_options $command {-levels 1} $arguments {-add} positional]
    if {[llength $positional] != 1 || [lindex $positional 0] eq {}} {
        error "$command: expected one list of objects, got \"$positional\""
    }
    set levels [dict get $opts -levels]
    if {$levels eq "all"} {
        set levels 0
    } elseif {![string is integer -strict $levels] || $levels < 1} {
        error "$command: expected -levels to be 1 or more, or all, got \"$levels\""
    }
    if {[schematic_show_fan_cmd [_token_list [lindex $positional 0]] $fanin $levels [dict get $opts -add]] != 0} {
        error [last_error_cmd]
    }
    return ""
}

proc schematic_show_fanin {args} {
    _return_usage_if_help schematic_show_fanin $args
    return [_schematic_show_fan schematic_show_fanin 1 $args]
}
register_command_help schematic_show_fanin \
    "schematic_show_fanin <objects> \[-levels <n>|all\] \[-add\] \[-help\] - Shows what drives objects in the schematic view" \
    "Shows the given objects of the current schematic and the cells and ports that drive them, across its hierarchy: an instance is traced from its inputs, a pin, net or port from its net. Stops at registers, latches and clock gates that read_liberty knows; without it, it goes on through them. An error, and nothing changes, when it reaches more than 5000 cells. Replaces what the view shows, unless -add is given." \
    {
        {<objects> {type token... required 1 description {A list of instance:, pin:, net: and port: tokens}}}
        {-levels {type str required 0 description {How many cells deep: 1 (the default) or more, or all, up to registers and ports, which needs read_liberty}}}
        {-add {type flag required 0 description {Keep what the view shows already}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc schematic_show_fanout {args} {
    _return_usage_if_help schematic_show_fanout $args
    return [_schematic_show_fan schematic_show_fanout 0 $args]
}
register_command_help schematic_show_fanout \
    "schematic_show_fanout <objects> \[-levels <n>|all\] \[-add\] \[-help\] - Shows what objects drive in the schematic view" \
    "Shows the given objects of the current schematic and the cells and ports they drive, across its hierarchy: an instance is traced from its outputs, an input pin through its cell, and another pin, a net or a port from its net. Stops at registers, latches and clock gates that read_liberty knows; without it, it goes on through them. An error, and nothing changes, when it reaches more than 5000 cells. Replaces what the view shows, unless -add is given." \
    {
        {<objects> {type token... required 1 description {A list of instance:, pin:, net: and port: tokens}}}
        {-levels {type str required 0 description {How many cells deep: 1 (the default) or more, or all, up to registers and ports, which needs read_liberty}}}
        {-add {type flag required 0 description {Keep what the view shows already}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc schematic_hide {args} {
    _return_usage_if_help schematic_hide $args
    if {[llength $args] != 1} {
        error "schematic_hide: expected one list of objects, got \"$args\""
    }
    if {[schematic_hide_cmd [_token_list [lindex $args 0]]] != 0} {
        error [last_error_cmd]
    }
    return ""
}
register_command_help schematic_hide \
    "schematic_hide <objects> \[-help\] - Takes objects out of the schematic view" \
    "Hides the given instances, with all that is shown inside them, and ports. The design doesn't change." \
    {
        {<objects> {type token... required 1 description {A list of instance: or port: tokens}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc schematic_open {args} {
    _return_usage_if_help schematic_open $args
    if {[llength $args] != 1} {
        error "schematic_open: expected one list of blocks, got \"$args\""
    }
    if {[schematic_open_cmd [_token_list [lindex $args 0]] 1] != 0} {
        error [last_error_cmd]
    }
    return ""
}
register_command_help schematic_open \
    "schematic_open <blocks> \[-help\] - Shows what is inside blocks, in the schematic view" \
    "Shows each block's inside in place: what was shown there when it was last open, else all of it. A block that the view doesn't show is added." \
    {
        {<blocks> {type token... required 1 description {A list of instance: tokens of blocks that have a netlist}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc schematic_close {args} {
    _return_usage_if_help schematic_close $args
    if {[llength $args] != 1} {
        error "schematic_close: expected one list of blocks, got \"$args\""
    }
    if {[schematic_open_cmd [_token_list [lindex $args 0]] 0] != 0} {
        error [last_error_cmd]
    }
    return ""
}
register_command_help schematic_close \
    "schematic_close <blocks> \[-help\] - Shows opened blocks as one symbol each again" \
    "Closes blocks that schematic_open, or showing something inside them, has opened. What they showed is kept for when they are opened again." \
    {
        {<blocks> {type token... required 1 description {A list of instance: tokens}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc schematic_collapse {args} {
    _return_usage_if_help schematic_collapse $args
    if {[llength $args] > 1 || ([llength $args] == 1 && [llength [lindex $args 0]] == 0)} {
        error "schematic_collapse: expected one list of buses, registers, buffers and trees, got \"$args\""
    }
    set kinds [expr {[llength $args] ? [lindex $args 0] : {buses registers buffers}}]
    foreach kind $kinds {
        if {$kind ni {buses registers buffers trees}} {
            error "schematic_collapse: expected buses, registers, buffers or trees, got \"$kind\""
        }
    }
    if {[schematic_collapse_cmd [expr {"buses" in $kinds}] [expr {"registers" in $kinds}] [expr {"buffers" in $kinds}] [expr {"trees" in $kinds}]] != 0} {
        error [last_error_cmd]
    }
    return ""
}
register_command_help schematic_collapse \
    "schematic_collapse \[<kinds>\] \[-help\] - Draws buses, registers, buffer chains and buffer trees of the schematic view as one each" \
    "Makes what the view shows smaller. buses: the ports or pins that are bits of a bus are one, and so is the wire between them, which is thick and has their number at its driver. Where some of its bits go elsewhere, they branch off, named by their numbers in the order in which they connect: addr\[7:0\], or addr\[0:7\] where the bits are reversed. registers: registers and latches that are bits of one bus by their names, such as data_reg\[3\] or data_reg_3_, are one symbol, with one bus pin for their data; set_schematic_register_split keeps those with different clock, set or reset nets apart. buffers: a chain of buffers and inverters, each driving only the next, is one; with an odd number of inverters, one of them stays on its own. trees: all the buffers and inverters that one net leads to through others, such as a clock's, are one buffer, with their number and how many are in a row, such as 212 buffers, 4 to 5 levels. The registers that they clock are one symbol for each kind of cell, whatever net they are on, unless registers is given too: then those of a bus stay apart. The tree has an output for each group of loads, which says how many nets it stands for. Branches with an odd number of inverters have one drawn after the tree, or before it where all branches are odd. Trees take symbols collapsed before apart, and what follows a clock gate is a tree of its own. Of the cells of a path shown by schematic_show_path, only the buffers between its ends are collapsed. Registers, buffers and trees need read_liberty. What is shown later isn't collapsed, but for its buses." \
    {
        {<kinds> {type str... required 0 description {A list of buses, registers, buffers and trees; the first three if omitted}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc schematic_expand {args} {
    _return_usage_if_help schematic_expand $args
    if {[llength $args] > 1 || ([llength $args] == 1 && [llength [lindex $args 0]] == 0)} {
        error "schematic_expand: expected one list of instances, got \"$args\""
    }
    if {[schematic_expand_cmd [_token_list [lindex $args 0]]] != 0} {
        error [last_error_cmd]
    }
    return ""
}
register_command_help schematic_expand \
    "schematic_expand \[<instances>\] \[-help\] - Draws what is collapsed in the schematic view each on its own again" \
    "Takes apart the symbols that the given instances are drawn in, or without instances every one, those of schematic_show_clock too, and every bus." \
    {
        {<instances> {type token... required 0 description {A list of instance: tokens, each one cell of a collapsed symbol; everything if omitted}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc _schematic_layer {command selectable names arguments} {
    if {[llength $arguments] ni {1 2}} {
        error "$command: expected a row and optionally true or false, got \"$arguments\""
    }
    lassign $arguments name value
    if {[llength $arguments] == 1} {
        set value -1
    } elseif {![string is boolean -strict $value]} {
        error "$command: expected true or false, got \"$value\""
    } else {
        set value [expr {$value ? 1 : 0}]
    }
    set state [schematic_layer_cmd $name $selectable $value]
    if {$state < 0} {
        error "$command: unknown row \"$name\" - expected one of $names"
    }
    return [expr {$state ? "true" : "false"}]
}

proc schematic_visible {args} {
    _return_usage_if_help schematic_visible $args
    return [_schematic_layer schematic_visible 0 {cells blocks ports nets pins cell_names cell_types net_names} $args]
}
register_command_help schematic_visible \
    "schematic_visible <row> \[<visible>\] \[-help\] - Returns, or sets, whether the schematic window shows a kind of object or text" \
    "The rows are those of the Layers panel while the schematic window is in front. All are shown at first except net_names." \
    {
        {<row> {type str required 1 description {One of cells, blocks, ports, nets, pins (their names), cell_names, cell_types, net_names}}}
        {<visible> {type bool required 0 description {true to show, false to hide; left out, nothing changes}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc schematic_selectable {args} {
    _return_usage_if_help schematic_selectable $args
    return [_schematic_layer schematic_selectable 1 {cells blocks ports nets pins} $args]
}
register_command_help schematic_selectable \
    "schematic_selectable <row> \[<selectable>\] \[-help\] - Returns, or sets, whether a click in the schematic window selects a kind of object" \
    "The rows are those of the Layers panel while the schematic window is in front. What is hidden can't be selected either." \
    {
        {<row> {type str required 1 description {One of cells, blocks, ports, nets, pins}}}
        {<selectable> {type bool required 0 description {true to select it by a click, false not to; left out, nothing changes}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc schematic_objects {args} {
    _return_usage_if_help schematic_objects $args
    if {[llength $args] > 0} {
        error "schematic_objects: expected no arguments, got \"$args\""
    }
    set tokens {}
    set count [schematic_objects_cmd]
    for {set i 0} {$i < $count} {incr i} {
        lappend tokens [schematic_objects_at_cmd $i]
    }
    return [sort_tokens_cmd $tokens]
}
register_command_help schematic_objects \
    "schematic_objects \[-help\] - Returns the instances and ports that the schematic view shows" \
    "Returns the tokens of the instances, also those inside opened blocks and those that are part of one symbol, and ports that the schematic view shows. Empty when it shows another schematic than the current one." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc schematic_write_svg {args} {
    _return_usage_if_help schematic_write_svg $args
    if {[llength $args] != 1} {
        error "schematic_write_svg: expected exactly one <filename> argument, got \"$args\""
    }
    if {[schematic_write_svg_cmd [_expand_path [lindex $args 0]]] != 0} {
        error [last_error_cmd]
    }
    return ""
}
register_command_help schematic_write_svg \
    "schematic_write_svg <filename> \[-help\] - Draws the schematic view as an SVG picture" \
    "Places and wires what the schematic view shows, and writes it as an SVG file, which a web browser opens. A net with pins that aren't shown is orange, with their number at its driver." \
    {
        {<filename> {type file required 1 description {The file to write}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc arm_move {args} {
    _return_usage_if_help arm_move $args
    if {[selected_locked_placement_count_cmd] > 0} {
        error "arm_move: FIXED or COVER placements are selected - unlock them first (set_placement_status PLACED)"
    }
    arm_move_cmd
    return ""
}
register_command_help arm_move \
    "arm_move \[-help\] - Arms Move for the current selection" \
    "Arms the Move tool, as Ctrl-M does in the GUI: click to set the start point, move the mouse, and click again to move the selection. Stays armed for another move until Escape; between moves, dragging a rectangle selects what moves next. Edit mode only, with something selected; refused when placements are selected together with other objects, and an error when a FIXED or COVER placement is selected." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- delete_selected_pieces (backed by delete_selected_pieces_cmd ->
# le_delete_selected_pieces) ---
proc delete_selected_pieces {args} {
    _return_usage_if_help delete_selected_pieces $args
    return [delete_selected_pieces_cmd]
}
register_command_help delete_selected_pieces \
    "delete_selected_pieces \[-help\] - Deletes the selected shape pieces, returning how many" \
    "Deletes each selected shape piece - a rect, polygon, path, via or via array - from its shape, as the Edit-mode Delete button and the Del key do in the GUI. A shape left with no geometry is deleted too; owners (a route, a terminal port, ...) stay. A selected extension object drawn in the layout (such as hello_marker:) is deleted whole, shapes and all; any other selected objects stay. Undoable, as one step. Returns how many pieces and objects were deleted." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- view mirroring (backed by set_view_flip_cmd/get_view_flip_cmd) ---
array set ::view_flip_names {none 0 horizontal 1 vertical 2}
array set ::view_flip_names_reverse {0 none 1 horizontal 2 vertical}

proc set_view_flip { flip } {
    _return_usage_if_help set_view_flip [list $flip]
    if {![info exists ::view_flip_names($flip)]} {
        error "set_view_flip: unknown flip \"$flip\" - expected one of [lsort [array names ::view_flip_names]]"
    }
    set_view_flip_cmd $::view_flip_names($flip)
    return ""
}
register_command_help set_view_flip \
    "set_view_flip <flip> \[-help\] - Mirrors the view horizontally or vertically, or not at all" \
    "Mirrors the design view: horizontal swaps left and right, vertical swaps top and bottom, none shows it as it is. The same area stays in view, clicks and the arrow keys follow what's on screen, and overlay text such as ruler labels stays readable; text in the design itself is mirrored. Saved with the session." \
    {
        {<flip> {type str required 1 description {One of none, horizontal, vertical}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_view_flip {args} {
    _return_usage_if_help get_view_flip $args
    return $::view_flip_names_reverse([get_view_flip_cmd])
}
register_command_help get_view_flip \
    "get_view_flip \[-help\] - Returns how the view is mirrored" \
    "Returns how the design view is mirrored: none, horizontal or vertical." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- placement snapping and rotate/flip (backed by
# set_placement_snap_mode_cmd/get_placement_snap_mode_cmd/
# is_placement_snap_mode_available_cmd/apply_placement_orientation_op_cmd) ---
array set ::placement_snap_names {none 0 site 1 fin 2 manufacturing 3}
array set ::placement_snap_names_reverse {0 none 1 site 2 fin 3 manufacturing}

proc set_placement_snap_mode { mode } {
    _return_usage_if_help set_placement_snap_mode [list $mode]
    if {![info exists ::placement_snap_names($mode)]} {
        error "set_placement_snap_mode: unknown mode \"$mode\" - expected one of [lsort [array names ::placement_snap_names]]"
    }
    set_placement_snap_mode_cmd $::placement_snap_names($mode)
    return ""
}
register_command_help set_placement_snap_mode \
    "set_placement_snap_mode <mode> \[-help\] - Sets what a moving placement snaps to" \
    "Sets what a moved placement snaps to: site (the default - a core cell snaps to the nearest row of its own site, in an orientation the row allows; anything else to the manufacturing grid), fin (the FinFET grid across the fins, the manufacturing grid along them), manufacturing (the manufacturing grid) or none." \
    {
        {<mode> {type str required 1 description {One of site, fin, manufacturing, none}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_placement_snap_mode {args} {
    _return_usage_if_help get_placement_snap_mode $args
    return $::placement_snap_names_reverse([get_placement_snap_mode_cmd])
}
register_command_help get_placement_snap_mode \
    "get_placement_snap_mode \[-help\] - Returns what a moving placement snaps to" \
    "Returns the placement snap mode: site, fin, manufacturing or none." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc placement_snap_mode_available { mode } {
    _return_usage_if_help placement_snap_mode_available [list $mode]
    if {![info exists ::placement_snap_names($mode)]} {
        error "placement_snap_mode_available: unknown mode \"$mode\" - expected one of [lsort [array names ::placement_snap_names]]"
    }
    return [is_placement_snap_mode_available_cmd $::placement_snap_names($mode)]
}
register_command_help placement_snap_mode_available \
    "placement_snap_mode_available <mode> \[-help\] - Returns whether a placement snap mode has anything to snap to" \
    "Returns true if <mode> has something to snap to: rows in the current layout for site, a FinFET grid for fin, a manufacturing grid for manufacturing; none always returns true." \
    {
        {<mode> {type str required 1 description {One of site, fin, manufacturing, none}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- shape resizing (backed by
# arm_resize_cmd/set_shape_snap_mode_cmd/get_shape_snap_mode_cmd/
# is_shape_snap_mode_available_cmd) ---
array set ::shape_kind_names {rect 0 polygon 1 path 2 via 3}
array set ::shape_snap_names {none 0 user 1 manufacturing 2 fin 3 tracks 4}
array set ::shape_snap_names_reverse {0 none 1 user 2 manufacturing 3 fin 4 tracks}

proc _shape_kind_code {command kind} {
    if {![info exists ::shape_kind_names($kind)]} {
        error "$command: unknown shape kind \"$kind\" - expected one of [lsort [array names ::shape_kind_names]]"
    }
    return $::shape_kind_names($kind)
}

proc _shape_snap_code {command mode} {
    if {![info exists ::shape_snap_names($mode)]} {
        error "$command: unknown snap mode \"$mode\" - expected one of [lsort [array names ::shape_snap_names]]"
    }
    return $::shape_snap_names($mode)
}

proc arm_resize {args} {
    _return_usage_if_help arm_resize $args
    arm_resize_cmd
    return ""
}
register_command_help arm_resize \
    "arm_resize \[-help\] - Arms the Resize tool for the selected shapes" \
    "Arms the Resize tool, as Ctrl-R does in the GUI: hovering an edge of a selected rect or polygon, or a path segment, highlights it; click it, move the mouse, and click again to resize (one undoable edit). Clicking another shape selects that one to resize. Escape cancels a resize, or disarms the tool. Edit mode only; not available while placements are selected." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_shape_snap_mode {kind args} {
    _return_usage_if_help set_shape_snap_mode [list $kind {*}$args]
    if {[llength $args] != 1} {
        error "set_shape_snap_mode: expected exactly 2 arguments (kind, mode), got [expr {1 + [llength $args]}]"
    }
    set mode [lindex $args 0]
    set kind_code [_shape_kind_code set_shape_snap_mode $kind]
    set mode_code [_shape_snap_code set_shape_snap_mode $mode]
    set path_like [expr {$kind eq "path" || $kind eq "via"}]
    if {($path_like && $mode eq "fin") || (!$path_like && $mode eq "tracks")} {
        error "set_shape_snap_mode: $kind shapes can't snap to $mode"
    }
    set_shape_snap_mode_cmd $kind_code $mode_code
    return ""
}
register_command_help set_shape_snap_mode \
    "set_shape_snap_mode <kind> <mode> \[-help\] - Sets what a resized or moved shape of one kind snaps to" \
    "Sets what a resized or moved shape of <kind> snaps to. Rects and polygons (Resize): user (the minor grid - the default), manufacturing, fin (the FinFET grid across the fins, the manufacturing grid along them) or none. Paths, vias and via arrays share one mode: user, manufacturing (a path's edges land on the grid), tracks (a path's centerline, or a via's origin, lands on a routing track of its layer) or none." \
    {
        {<kind> {type str required 1 description {rect, polygon, path or via}}}
        {<mode> {type str required 1 description {none, user, manufacturing, fin (rect/polygon) or tracks (path/via)}}}
    }

proc get_shape_snap_mode {kind} {
    _return_usage_if_help get_shape_snap_mode [list $kind]
    return $::shape_snap_names_reverse([get_shape_snap_mode_cmd [_shape_kind_code get_shape_snap_mode $kind]])
}
register_command_help get_shape_snap_mode \
    "get_shape_snap_mode <kind> \[-help\] - Returns what a resized or moved shape of one kind snaps to" \
    "Returns the snap mode for <kind>: none, user, manufacturing, fin or tracks. See set_shape_snap_mode." \
    {
        {<kind> {type str required 1 description {rect, polygon, path or via}}}
    }

proc shape_snap_mode_available {kind args} {
    _return_usage_if_help shape_snap_mode_available [list $kind {*}$args]
    if {[llength $args] != 1} {
        error "shape_snap_mode_available: expected exactly 2 arguments (kind, mode), got [expr {1 + [llength $args]}]"
    }
    set mode [lindex $args 0]
    return [is_shape_snap_mode_available_cmd [_shape_kind_code shape_snap_mode_available $kind] [_shape_snap_code shape_snap_mode_available $mode]]
}
register_command_help shape_snap_mode_available \
    "shape_snap_mode_available <kind> <mode> \[-help\] - Returns whether a resize snap mode has anything to snap to" \
    "Returns true if <kind> offers <mode> and there's something to snap to: always for none and user, a manufacturing grid for manufacturing, a FinFET grid for fin, and routing tracks on a selected path's layer for tracks." \
    {
        {<kind> {type str required 1 description {rect, polygon or path}}}
        {<mode> {type str required 1 description {none, user, manufacturing, fin or tracks}}}
    }

# Shared by rotate_placement/flip_placement - raises a Tcl error naming
# why le_apply_placement_orientation_op refused.
proc apply_placement_orientation_op_checked {command op} {
    switch -- [apply_placement_orientation_op_cmd $op] {
        0 { return "" }
        1 { error "$command: no placement is selected" }
        2 { error "$command: not allowed right now - a move is under way, or site snapping is on and the row's site SYMMETRY doesn't permit it" }
        3 { error "$command: FIXED or COVER placements are selected - unlock them first (set_placement_status PLACED)" }
        default { error "$command: failed" }
    }
}

proc rotate_placement {args} {
    _return_usage_if_help rotate_placement $args
    return [apply_placement_orientation_op_checked rotate_placement 0]
}
register_command_help rotate_placement \
    "rotate_placement \[-help\] - Rotates the selected placements 90 degrees counterclockwise" \
    "Rotates each selected placement 90 degrees counterclockwise about its center (N, W, S, E), as one undoable edit. An error if no placement is selected, one is FIXED or COVER, a move is under way, or site snapping is on and the row's site doesn't allow R90." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc flip_placement { direction } {
    _return_usage_if_help flip_placement [list $direction]
    switch -- $direction {
        horizontal { return [apply_placement_orientation_op_checked flip_placement 1] }
        vertical { return [apply_placement_orientation_op_checked flip_placement 2] }
        default { error "flip_placement: unknown direction \"$direction\" - expected horizontal or vertical" }
    }
}
register_command_help flip_placement \
    "flip_placement <direction> \[-help\] - Flips the selected placements horizontally or vertically" \
    "Flips each selected placement about its center, as one undoable edit: horizontal mirrors it left-right (N to FN), vertical top-bottom (N to FS). An error if no placement is selected, one is FIXED or COVER, a move is under way, or site snapping is on and the row's site symmetry doesn't allow it." \
    {
        {<direction> {type str required 1 description {horizontal or vertical}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_placement_status { status args } {
    _return_usage_if_help set_placement_status [list $status {*}$args]
    set status [string toupper $status]
    if {$status ni {UNPLACED PLACED FIXED COVER SOFTFIXED}} {
        error "set_placement_status: unknown status \"$status\" - expected UNPLACED, PLACED, FIXED, COVER or SOFTFIXED"
    }
    set placements [concat {*}$args]
    if {[llength $placements] == 0} {
        set placements [lsearch -all -inline -glob [get_selection] placement:*]
    }
    if {[llength $placements] == 0} {
        error "set_placement_status: no placements given or selected"
    }
    if {[is_move_anchored_cmd]} {
        error "set_placement_status: a move is under way - finish or cancel it (Escape) first"
    }
    foreach placement $placements {
        update_placement $placement -placement_status $status
    }
    # Placements given a hidden status would vanish from the view.
    if {![get_placement_status_visible $status]} {
        set_placement_status_visible $status 1
    }
    return [llength $placements]
}
register_command_help set_placement_status \
    "set_placement_status <status> \[<placements>...\] \[-help\] - Sets the status of placements, the selected ones by default" \
    "Sets the DEF status of the given placements, or of the selected ones, as one undoable edit, and returns how many changed. If that status is hidden in the Layers panel it's shown again, so they don't disappear. FIXED and COVER placements can't be moved, rotated or flipped until unlocked. An error while a move is under way. The GUI's Lock and Unlock buttons use FIXED and PLACED." \
    {
        {<status> {type str required 1 description {UNPLACED, PLACED, FIXED, COVER or SOFTFIXED}}}
        {<placements> {type token... required 0 description {Placement tokens - the selected placements if omitted}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- read_lef/read_def/source/dump_png - wrapped so they get -help and
# help-system registration like every other command (`source` is Tcl's
# own builtin, otherwise never registered). All four take a real filesystem path
# as their own single positional argument (`type file`, not the generic
# `type str` every other string-typed argument elsewhere uses) -
# complete_command's own _file_positional_name (below) looks for exactly
# that type to offer filesystem completion, rather than a separate
# hardcoded command-name list.
#
# Each `rename`s the real command out of the way first - a Tcl proc
# can't otherwise both claim a command's real,
# expected name *and* still call through to what it's replacing.
# read_lef/read_def: return code/error semantics are those of the raw
# commands (an int, 0 on success). source: `uplevel 1` (not a plain call) is load-bearing,
# not defensive style - the real `source` command evaluates a script in
# whatever scope *it* was called from; calling the renamed command
# directly from inside this wrapper proc would instead trap the sourced
# script's own top-level `set`s etc. in *this proc's* local scope,
# discarding them the moment it returns, since that's now the renamed
# command's own immediate caller. `uplevel 1` calls it one frame up
# instead - from wherever this wrapper's own caller actually is - so it
# sees the real, original caller's scope, exactly like the unwrapped
# command would have (a variable a sourced script sets lands in the
# right scope whether `source` is called at top level or from inside
# another proc).
# Expands a leading `~` or `~/` to $HOME in a file argument; the readers
# and writers open paths as given, and Tcl 9's file commands no longer
# expand `~`.
proc _expand_path {path} {
    if {$path eq "~" || [string match "~/*" $path]} {
        return "$::env(HOME)[string range $path 1 end]"
    }
    return $path
}

# Shared by read_lef/read_def/read_verilog: pulls the required
# `-library <name>` flag out of `arglist`,
# returning {library_name remaining_args}.
proc _take_library_flag {command arglist} {
    set library ""
    set rest {}
    set n [llength $arglist]
    for {set i 0} {$i < $n} {incr i} {
        set arg [lindex $arglist $i]
        if {$arg eq "-library"} {
            incr i
            if {$i >= $n} {
                error "$command: -library needs a library name"
            }
            set library [lindex $arglist $i]
        } else {
            lappend rest $arg
        }
    }
    if {$library eq ""} {
        error "$command: -library <name> is required"
    }
    return [list $library $rest]
}

rename read_lef _read_lef_cmd
proc read_lef {args} {
    _return_usage_if_help read_lef $args
    lassign [_take_library_flag read_lef $args] library positional
    if {[llength $positional] != 1} {
        error "read_lef: expected exactly one <path> argument, got \"$positional\""
    }
    return [_read_lef_cmd [_expand_path [lindex $positional 0]] $library]
}
register_command_help read_lef \
    "read_lef -library <name> <path> \[-help\] - Reads a LEF file into the shared Technology and a named Library" \
    "Reads a LEF file - technology, cells, or both - into the session. Call it more than once to add a technology file and then cell libraries. Each MACRO becomes a design in the -library library, which is created if it doesn't exist; if that library has no design of that name but another library has exactly one with no abstract (e.g. from read_def or read_verilog), that design gets the abstract instead. A MACRO whose design in the -library library already has an abstract view, a repeated PIN within a MACRO, and a repeated LAYER, VIA, VIARULE, SITE or PROPERTYDEFINITIONS entry are skipped with a warning. Returns 0 on success, nonzero on an error (the details are printed)." \
    {
        {-library {type str required 1 description {Library to read the LEF's macros into - created if it doesn't exist}}}
        {<path> {type file required 1 description {LEF file to read}}}
    }

rename read_def _read_def_cmd
proc read_def {args} {
    _return_usage_if_help read_def $args
    if {"-placements_only" in $args} {
        array set opts [_parse_options read_def {-layout ""} $args {-placements_only} positional]
        if {"-library" in $positional} {
            error "read_def: -library and -placements_only are mutually exclusive"
        }
        if {[llength $positional] != 1} {
            error "read_def: expected exactly one <path> argument, got \"$positional\""
        }
        return [read_def_placements_cmd [_expand_path [lindex $positional 0]] $opts(-layout)]
    }
    lassign [_take_library_flag read_def $args] library positional
    if {[llength $positional] != 1} {
        error "read_def: expected exactly one <path> argument, got \"$positional\""
    }
    return [_read_def_cmd [_expand_path [lindex $positional 0]] $library]
}
register_command_help read_def \
    "read_def -library <name> <path> | -placements_only \[-layout <token>\] <path> \[-help\] - Reads a DEF file into a new Layout, or its placements into an existing one" \
    "Reads a DEF file as a layout. The technology and cells it uses must already be read with read_lef. The design goes into the -library library, which is created if it doesn't exist; if that library has no design of that name but another library has exactly one with no layout (e.g. from read_verilog), that design gets the layout instead. A design in the -library library that already has a layout is an error. Each component's cell is looked up in the -library library first, then in whichever library alone has a cell of that name. With -placements_only, reads only the DEF's UNITS and COMPONENTS into the existing layout -layout (the current layout if omitted), which must be of the DEF's DESIGN: each placement named by a placed component takes its status, location and orientation, even a FIXED or COVER one; nothing else changes. A component with no placement (UNPLACED, or none given) leaves its placement as it is. A component that names no placement is reported as a warning. One whose cell differs from its placement's, or with an unrecognized orientation, is an error: that placement is left unchanged, the others are still updated, and the command returns nonzero. A file with no COMPONENTS section is an error. It is one undo step, and if an update fails, none is applied. Returns 0 on success, nonzero on an error (the details are printed)." \
    {
        {-library {type str required 0 description {Library to read the DEF's design into - created if it doesn't exist; required unless -placements_only}}}
        {-placements_only {type flag required 0 description {Update an existing layout's placements from the DEF's COMPONENTS only}}}
        {-layout {type token required 0 description {With -placements_only, the layout to update - defaults to the current Layout}}}
        {<path> {type file required 1 description {DEF file to read}}}
    }

# read_verilog/link - no `rename` dance needed here,
# same reasoning as write_lef/write_def just below: read_verilog_cmd/
# link_unresolved_instances_cmd (le_tcl_shim.cpp) are already distinctly
# named from the proc names defined here (link's own underlying C++/API/
# shim names stay link_unresolved_instances/le_link_unresolved_instances -
# only this TCL-facing command name is shortened). Hand-rolled
# flag parsing, same shape as write_lef's own below - -netlist/-rtl are
# bare mutually-exclusive flags (exactly one required) rather than
# {flag value} pairs.
proc read_verilog {args} {
    _return_usage_if_help read_verilog $args
    lassign [_take_library_flag read_verilog $args] library args
    set opts [_parse_options read_verilog {} $args {-netlist -rtl} positional]
    if {[dict get $opts -netlist] && [dict get $opts -rtl]} {
        error "read_verilog: -netlist and -rtl are mutually exclusive"
    }
    if {![dict get $opts -netlist] && ![dict get $opts -rtl]} {
        error "read_verilog: exactly one of -netlist or -rtl is required"
    }
    set is_netlist [dict get $opts -netlist]
    if {[llength $positional] < 1} {
        error "read_verilog: expected at least one <path> argument, got \"$args\""
    }
    return [read_verilog_cmd [join [lmap p $positional {_expand_path $p}]] $is_netlist $library]
}
register_command_help read_verilog \
    "read_verilog -netlist|-rtl -library <name> <path> \[<path> ...\] \[-help\] - Reads one or more SystemVerilog/Verilog files" \
    "Reads one or more SystemVerilog/Verilog files, compiled together, as schematics. -netlist elaborates a gate-level netlist fully (parameters, generate blocks); a module instantiated with non-default parameter values gets a design per set of values, named as Design Compiler names them (e.g. fifo_WIDTH8) and linked to the module's design by base_design; the instance's .parameters keeps the values, as it does for a cell with no module. cells read with read_lef but with no Verilog of their own get stub modules automatically, so their instances resolve. With -netlist an instance gets a pin for each bit of a bus port (e.g. A\[1\]), connected to that bit of a bus, part-select or concatenation; a constant bit has no net and is in the pin's raw_expression. A connection that is logic, or several bits wide on a cell with neither Verilog nor LEF, is an error. An assign of one net to another keeps both nets and joins them (see joined_to in update_net), so either name finds the signal. An instance or net declared in a generate block is named with it, as g\[0\].w or, in a conditional block, b.w; an unnamed block is genblk1, genblk2 and so on. An instance array u \[1:0\] is read as u\[1\] and u\[0\], each connected to its own bits; one of a cell with neither Verilog nor LEF is an error. Two instances of one name are an error, and so is an escaped name that spells another net's bit, such as \\w\[0\] beside a bus w, unless an assign joins the two. Verilog's built-in gates are left out with a warning. An assign of a constant ties the net to it (see .constant). An assign of logic and an always or initial block are left out with a warning, and a wand, tri1 or the like is read as a wire with one; the schematic's .left_out says what was left out. A module with no instances is a cell: signals don't connect through its assigns. -rtl only parses, keeping anything it can't read as a placeholder instance and a connection to a concatenation or part-select as text, with a warning. New designs go into the -library library, which is created if it doesn't exist; if that library has no design of a module's name but another library has exactly one with no schematic (e.g. a cell from read_lef), that design gets the schematic instead. A design in the -library library that already has a schematic is an error. Instances are linked to known designs afterwards (see link). Returns 0 on success, nonzero on an error (the details are printed)." \
    {
        {-netlist {type flag required 0 description {Full-elaboration flavor for a gate-level netlist}}}
        {-rtl {type flag required 0 description {Syntax-only flavor, tolerant of invalid/unsupported content}}}
        {-library {type str required 1 description {Library to read new designs into - created if it doesn't exist}}}
        {<path> {type file... required 1 description {One or more SystemVerilog/Verilog files to read together}}}
    }

proc write_verilog {args} {
    _return_usage_if_help write_verilog $args
    array set opts [_parse_options write_verilog {-schematic ""} $args {-empty_modules} positional]
    if {[llength $positional] != 1} {
        error "write_verilog: expected exactly one <filename> argument, got \"$positional\""
    }
    if {[write_verilog_cmd [_expand_path [lindex $positional 0]] $opts(-schematic) $opts(-empty_modules)] != 0} {
        error "write_verilog: [last_error_cmd]"
    }
    return ""
}
register_command_help write_verilog \
    "write_verilog \[-schematic <token>\] \[-empty_modules\] <filename> \[-help\] - Writes a Verilog netlist" \
    "Writes the module of -schematic (the current schematic if omitted) and each module below it, once each, as a structural Verilog netlist that read_verilog -netlist reads back as the same objects. Anything that can't be written correctly is an error that names it, and leaves the file as it was: a schematic whose read left logic out (see .left_out) or read with -rtl, a pin its cell doesn't have, or a net and an instance of one name. A module with no instances is a cell and isn't written: one with a LEF view silently, another with a warning that lists it, unless an assign joins or ties its nets. -empty_modules writes those with nothing at all in them too. An instance of a cell read with parameters is written with their values. Comments, attributes and directives aren't kept by the read, and declared nets that nothing connects to aren't either. An unconnected bit of a bus port gets a wire of its own, unconnected_1 and so on, and unconnected supply pins aren't written." \
    {
        {-schematic {type token required 0 description {Schematic to write - defaults to the current Schematic}}}
        {-empty_modules {type flag required 0 description {Also write modules with nothing in them, which are otherwise taken to be cells}}}
        {<filename> {type file required 1 description {Output Verilog file path}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc write_verilog_stubs {args} {
    _return_usage_if_help write_verilog_stubs $args
    array set opts [_parse_options write_verilog_stubs {-library ""} $args {} positional]
    if {[llength $positional] != 1} {
        error "write_verilog_stubs: expected exactly one <filename> argument, got \"$args\""
    }
    set filename [_expand_path [lindex $positional 0]]
    if {[write_verilog_stubs_cmd $filename $opts(-library)] != 0} {
        error "write_verilog_stubs: failed to write \"$filename\": [last_error_cmd]"
    }
    return ""
}
register_command_help write_verilog_stubs \
    "write_verilog_stubs \[-library <token>\] <filename> \[-help\] - Writes stub Verilog modules for a Library's LEF-only Designs" \
    "Writes an empty Verilog module for every design in -library (or the only library, if there's just one) that has an abstract but no schematic - the cells read from LEF only. Bit-numbered pins such as addr_in\[0\]..addr_in\[7\] become one bus port when their bits are contiguous and share a direction. read_verilog -netlist already does this for itself; use this to see or reuse the stubs." \
    {
        {-library {type token required 0 description {Library to write stubs for - the only library, if omitted}}}
        {<filename> {type file required 1 description {Output Verilog file path}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc link {args} {
    _return_usage_if_help link $args
    if {[llength $args] != 0} {
        error "link: expected no arguments, got \"$args\""
    }
    return [link_unresolved_instances_cmd]
}
register_command_help link \
    "link \[-help\] - Re-resolves unlinked Instance references" \
    "Resolves instances whose design wasn't known when they were read - e.g. after a later read_lef supplies a cell a netlist uses. read_verilog does this automatically. Then matches each layout's placements, routes and pins to its schematic, and gives a net or port with no use one: a linked pin's (DEF PINS USE), else a linked route's (DEF NETS USE), else the one use every pin of the net reaches when that isn't SIGNAL (e.g. a net reaching only POWER cell pins is POWER). A port with no use takes its net's. A use already set is kept. A linked route's non-default rule and the nets shielding it move to its net, unless the net's routes have different ones. A net that already has others keeps them, and that is reported as an error. Returns the number of instances newly resolved." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# write_lef/write_def - no `rename` dance
# needed here unlike read_lef/read_def above: write_lef_cmd/write_def_cmd
# (le_tcl_shim.cpp) are already distinctly named from the write_lef/
# write_def proc names below, so there's no real command to shadow.
# Hand-rolled flag parsing (not the generated get_<type>/create_<type>
# machinery, which is per-class CRUD, not a plain action command) -
# mirrors zoom_area's own {flag value} loop shape just above, extended
# with a couple of bare (no-value) flags.
proc write_lef {args} {
    _return_usage_if_help write_lef $args
    array set opts [_parse_options write_lef {-abstract "" -library "" -abstracts ""} $args {-include_tech -tech_only} positional]
    if {[llength $positional] != 1} {
        error "write_lef: expected exactly one <filename> argument, got \"$args\""
    }
    if {$opts(-include_tech) && $opts(-tech_only)} {
        error "write_lef: -include_tech and -tech_only are mutually exclusive"
    }
    # -abstract (a single Abstract) is
    # mutually exclusive with -library/-abstracts (the whole-Library-or-
    # explicit-list mode) - mixing them has no sensible meaning. -library
    # and -abstracts *can* be combined (-abstracts
    # narrows -library's own full Design list down to just the given
    # ones) - write_lef_cmd's own resolution order (see its .cpp comment)
    # handles that; -abstracts alone (no -library) is also allowed, a
    # deliberate relaxation of the item's own strict "-abstracts under
    # -library" framing since an explicit token list already fully
    # determines what to write on its own.
    if {$opts(-abstract) ne "" && ($opts(-library) ne "" || $opts(-abstracts) ne "")} {
        error "write_lef: -abstract cannot be combined with -library/-abstracts"
    }
    # Matches le::LefLayerWriteMode: 0=NONE, 1=INCLUDE_WITH_ABSTRACT,
    # 2=TECHNOLOGY_ONLY.
    set mode 0
    if {$opts(-tech_only)} {
        set mode 2
    } elseif {$opts(-include_tech)} {
        set mode 1
    }
    set filename [_expand_path [lindex $positional 0]]
    # A plain space-separated word list - write_lef_cmd (le_tcl_shim.cpp)
    # splits it back apart the same way, safe since no friendly id this
    # codebase generates ever contains whitespace. -abstract (singular)
    # folds into the same "tokens" argument as a one-element list.
    set abstract_tokens [expr {$opts(-abstract) ne "" ? $opts(-abstract) : [join $opts(-abstracts)]}]
    if {[write_lef_cmd $filename $abstract_tokens $opts(-library) $mode] != 0} {
        error "write_lef: failed to write LEF to \"$filename\": [last_error_cmd]"
    }
    return ""
}
register_command_help write_lef \
    "write_lef \[-abstract <token>\] \[-library <token>\] \[-abstracts <tokens>\] \[-include_tech\] \[-tech_only\] <filename> \[-help\] - Writes a LEF file" \
    "Writes a LEF file. -abstract writes one abstract's MACRO (the current abstract if -abstract, -library and -abstracts are all omitted); -library writes a MACRO for every abstract in a library, and -abstracts limits that to the ones listed (or works alone). Technology layers are left out unless -include_tech is given; -tech_only writes only them." \
    {
        {-abstract {type token required 0 description {A single Abstract to write - defaults to the current Abstract if this, -library, and -abstracts are all omitted}}}
        {-library {type token required 0 description {Write a MACRO for every Abstract in every Design of this Library}}}
        {-abstracts {type token required 0 description {Abstracts to write - limits -library to these, or works alone}}}
        {-include_tech {type flag required 0 description {Also write every Technology layer alongside the MACRO(s)}}}
        {-tech_only {type flag required 0 description {Write only Technology layers, no MACRO at all}}}
        {<filename> {type file required 1 description {Output LEF file path}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc write_def {args} {
    _return_usage_if_help write_def $args
    array set opts [_parse_options write_def {-layout ""} $args {} positional]
    if {[llength $positional] != 1} {
        error "write_def: expected exactly one <filename> argument, got \"$args\""
    }
    set filename [_expand_path [lindex $positional 0]]
    if {[write_def_cmd $filename $opts(-layout)] != 0} {
        error "write_def: failed to write DEF to \"$filename\": [last_error_cmd]"
    }
    return ""
}
register_command_help write_def \
    "write_def \[-layout <token>\] <filename> \[-help\] - Writes a DEF file" \
    "Writes the layout -layout (the current layout if omitted) as a DEF file." \
    {
        {-layout {type token required 0 description {Layout to write - defaults to the current Layout}}}
        {<filename> {type file required 1 description {Output DEF file path}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# SPEF files, read into and written from NetParasitics (docs/PARASITICS.md).
proc read_liberty {args} {
    _return_usage_if_help read_liberty $args
    set opts [_parse_options read_liberty {-skip {}} $args {-symbols -verbose} positional]
    # A file, or a list of them as glob gives.
    set files {}
    foreach argument $positional {
        set path [_expand_path $argument]
        if {[file exists $path] || ![string is list $argument]} {
            lappend files $path
        } elseif {[string match -* $argument]} {
            error "read_liberty: unknown option $argument"
        } else {
            foreach file $argument {
                lappend files [_expand_path $file]
            }
        }
    }
    if {[llength $files] == 0} {
        error "read_liberty: expected one or more Liberty files"
    }
    if {[dict get $opts -symbols] && ([dict get $opts -skip] ne {} || [dict get $opts -verbose])} {
        error "read_liberty: -symbols reads only what cells do, so -skip and -verbose don't go with it"
    }
    set count [read_liberty_cmd $files [dict get $opts -skip] [dict get $opts -verbose] [dict get $opts -symbols]]
    if {$count < 0} {
        error [last_error_cmd]
    }
    set libraries {}
    for {set i 0} {$i < $count} {incr i} {
        lappend libraries [read_liberty_at_cmd $i]
    }
    puts -nonewline [read_liberty_messages_cmd]
    return $libraries
}
register_command_help read_liberty \
    "read_liberty \[-symbols\] \[-skip <kinds>\] \[-verbose\] <files>... \[-help\] - Reads Liberty libraries" \
    "Reads Liberty libraries (.gz too) with their cells, pins, timing arcs and tables, and returns their tokens in file order. The schematic view then draws each cell as the gates of its function, a multiplexer as one, and a register, latch or clock gate as a box with its clock and its active low pins marked; a cell with a function that needs an input twice, or with several outputs and no state, stays a box. With -symbols only that is read, which takes far less memory, and nothing is returned. Files are read in parallel (set_max_concurrency), with the same result for any number of threads. An error in one file reads none of them. A library with the name of a loaded one replaces it, with a warning. Cells are drawn by name: where two libraries have a cell of one name, as the one read last says, also after that library is deleted. Libraries are not saved by write_db nor undone; delete_liberty_library removes one. See docs/LIBERTY.md for the objects and messages." \
    {
        {<files> {type file... required 1 description {Liberty files, or lists of them}}}
        {-symbols {type flag required 0 description {Read only what each cell does, for the schematic view}}}
        {-skip {type str required 0 description {Data to leave out, to save memory: a list of ccs (output current, receiver capacitance, driver waveforms), noise (CCS noise and older noise data) and lvf (statistical tables); the library's .skipped lists them}}}
        {-verbose {type flag required 0 description {Report each attribute that isn't read, with how often a library has it}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc liberty_report {args} {
    _return_usage_if_help liberty_report $args
    set opts [_parse_options liberty_report {-cells {}} $args {-unsupported} positional]
    foreach argument $positional {
        if {[string match -* $argument]} {
            error "liberty_report: unknown option $argument"
        }
    }
    if {[llength $positional] != 1} {
        error "liberty_report: expected one library"
    }
    set report [liberty_report_cmd [lindex $positional 0] [dict get $opts -cells] [dict get $opts -unsupported]]
    if {$report eq {}} {
        error [last_error_cmd]
    }
    puts -nonewline $report
    return ""
}
register_command_help liberty_report \
    "liberty_report \[-cells <pattern>\] \[-unsupported\] <library> \[-help\] - Prints a summary of a Liberty library" \
    "Prints a loaded library's file, units, nominal conditions, thresholds and supplies; how many cells, pins, arcs and tables it has, and its CCS, LVF, AOCV and noise data; what was skipped when it was read; and how many attributes aren't read. Values are in SI units, named as printed." \
    {
        {<library> {type token required 1 description {The library, as liberty_library:NAME}}}
        {-cells {type str required 0 description {Also list the cells whose names match this pattern (* and ?), one row each: area, pins, arcs and kind}}}
        {-unsupported {type flag required 0 description {Also list each attribute that isn't read and how often the library has it}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc read_spef {args} {
    _return_usage_if_help read_spef $args
    set opts [_parse_options read_spef {-rc_corner default -scale_res 1 -scale_cap 1 -scale_coupling 1 -path {}} $args {} positional]
    if {[llength $positional] != 1} {
        error "read_spef: expected exactly one <filename> argument, got \"$positional\""
    }
    foreach flag {-scale_res -scale_cap -scale_coupling} {
        if {![string is double -strict [dict get $opts $flag]]} {
            error "read_spef: $flag must be a number, got \"[dict get $opts $flag]\""
        }
    }
    set corner [read_spef_cmd [_expand_path [lindex $positional 0]] [dict get $opts -rc_corner] [dict get $opts -scale_res] \
        [dict get $opts -scale_cap] [dict get $opts -scale_coupling] [dict get $opts -path]]
    if {$corner eq {}} {
        error [last_error_cmd]
    }
    return $corner
}
register_command_help read_spef \
    "read_spef \[-rc_corner <corner>\] \[-scale_res <factor>\] \[-scale_cap <factor>\] \[-scale_coupling <factor>\] \[-path <instance>\] <filename> \[-help\] - Reads a SPEF file's parasitics into an RC corner" \
    "Reads the RC networks of a SPEF file into net parasitics at an RC corner, made if it doesn't exist, and returns the corner's token. Nets, pins and ports are found by name from the current schematic; a net that crosses hierarchy may be named by any of its segments. Reading is not incremental: the parasitics at the corner of everything the file describes are cleared first, including nets it doesn't have. With -path the file describes a block from its pins inward, and it joins the file of the level above at those pins, whichever is read first; without -path it describes the design but for blocks with files of their own, which keep theirs. A file extracted flat can't be combined with files of its blocks, which is an error. A value given as min:typ:max is read as its typical value. Nets and pins the design doesn't have, and coupling capacitances to nets not in the file (which become ground capacitances), are reported as warnings with a count; inductors, physical nets and *DEFINE are ignored. After an error nothing is read and the corner is as it was. It is one undo step. Parasitics are not saved by write_db." \
    {
        {-rc_corner {type str required 0 description {RC corner to read into, a name or a token - created if it doesn't exist; default if omitted}}}
        {-scale_res {type double required 0 description {Factor to multiply resistances by}}}
        {-scale_cap {type double required 0 description {Factor to multiply ground capacitances by}}}
        {-scale_coupling {type double required 0 description {Factor to multiply coupling capacitances by}}}
        {-path {type str required 0 description {Instance the file describes, a path or a token - its names are below that instance; the current schematic if omitted}}}
        {<filename> {type file required 1 description {SPEF file to read}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc write_spef {args} {
    _return_usage_if_help write_spef $args
    set opts [_parse_options write_spef {-rc_corner {}} $args {} positional]
    if {[llength $positional] != 1} {
        error "write_spef: expected exactly one <filename> argument, got \"$positional\""
    }
    if {[write_spef_cmd [_expand_path [lindex $positional 0]] [dict get $opts -rc_corner]] != 0} {
        error "write_spef: [last_error_cmd]"
    }
    return ""
}
register_command_help write_spef \
    "write_spef \[-rc_corner <corner>\] <filename> \[-help\] - Writes an RC corner's parasitics as a SPEF file" \
    "Writes the net parasitics at an RC corner as a SPEF file, naming nets and pins from the current schematic, in ns, fF and ohms. A net with only a reduced pi model is written as an *R_NET, any other as a *D_NET. Two pins on one node are written as two nodes joined by a 0 ohm resistor. Parasitics of nets not in the current design are skipped with a warning." \
    {
        {-rc_corner {type str required 0 description {RC corner to write, a name or a token - may be omitted when there is only one}}}
        {<filename> {type file required 1 description {Output SPEF file path}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# Native database files: the whole
# database in one .led file, readable by every later Layout Engine.
# write_db errors on failure like write_def; read_db returns a status like
# read_def (the details are printed either way).
# Splits a db command's args into its one <filename> and whether -no_session
# was given; errors (naming `command`) otherwise.
proc ::db_command_args {command args_list} {
    set with_session 1
    set positional {}
    foreach arg $args_list {
        if {$arg eq "-no_session"} {
            set with_session 0
        } else {
            lappend positional $arg
        }
    }
    if {[llength $positional] != 1} {
        error "$command: expected exactly one <filename> argument, got \"$args_list\""
    }
    return [list [_expand_path [lindex $positional 0]] $with_session]
}

proc write_db {args} {
    _return_usage_if_help write_db $args
    lassign [::db_command_args write_db $args] filename with_session
    if {[write_db_cmd $filename $with_session] != 0} {
        error "write_db: failed to write \"$filename\": [last_error_cmd]"
    }
    return ""
}
register_command_help write_db \
    "write_db <filename> \[-no_session\] \[-help\] - Saves the whole database to a native .led file" \
    "Saves everything read or created so far - technology, libraries, designs, schematics and layouts - to one native Layout Engine database file (.led by convention), which read_db loads back exactly and later Layout Engine versions can still read. The session goes with it - the open view, the viewport and layer/purpose/filter visibility - unless -no_session is given. An existing file is only replaced once the new one is completely written. Afterwards the design counts as saved." \
    {
        {<filename> {type file required 1 description {Output .led file path}}}
        {-no_session {type flag required 0 description {Save the database only, not the session}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc replace_report_table {args} {
    _return_usage_if_help replace_report_table $args
    set opts [_parse_options replace_report_table {-name {} -description {} -source {} -columns {} -rows {}} $args]
    _require_options replace_report_table $opts {-name}
    set table [replace_report_table_cmd [dict get $opts -name] [dict get $opts -description] [dict get $opts -source] \
        [dict get $opts -columns] [dict get $opts -rows]]
    if {$table eq {}} {
        error [last_error_cmd]
    }
    return $table
}
register_command_help replace_report_table \
    "replace_report_table -name <name> \[-description <text>\] \[-source <label>\] \[-columns <list>\] \[-rows <list>\] \[-help\] - Creates a report table, replacing any of the same name" \
    "Creates a table of check results and returns its token, first deleting the report table of the same name if there is one. Each column is {name ?type? ?units?}, type STRING, INTEGER or REAL (STRING if omitted, and how the Reports panel sorts it). Each row is {status cell...}: a status label such as pass, fail, review or error, then one cell per column. Report tables live in the session only: write_db doesn't save them. It is one undo step." \
    {
        {-name {type str required 1 description {The table's name, also its CSV file's name}}}
        {-description {type str required 0 description {What the table reports}}}
        {-source {type str required 0 description {The tool or check that made it, for delete_report_tables -source}}}
        {-columns {type str required 0 description {The columns, each {name ?type? ?units?}}}}
        {-rows {type str required 0 description {The rows, each {status cell...}}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc delete_report_tables {args} {
    _return_usage_if_help delete_report_tables $args
    set opts [_parse_options delete_report_tables {-source {}} $args]
    if {![dict exists $args -source]} {
        error "delete_report_tables: -source is required"
    }
    set deleted [delete_report_tables_cmd [dict get $opts -source]]
    if {$deleted < 0} {
        error "delete_report_tables: [last_error_cmd]"
    }
    return $deleted
}
register_command_help delete_report_tables \
    "delete_report_tables -source <label> \[-help\] - Deletes every report table made by one source" \
    "Deletes every report table whose source is <label>, leaving the others, so a check can clear its earlier results before writing new ones. Returns how many it deleted. It is one undo step." \
    {
        {-source {type str required 1 description {The source label to delete the tables of}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc write_report_csv {args} {
    _return_usage_if_help write_report_csv $args
    set opts [_parse_options write_report_csv {-tables {}} $args {} positional]
    if {[llength $positional] != 1} {
        error "write_report_csv: expected exactly one <directory> argument, got \"$positional\""
    }
    set written [write_report_csv_cmd [_expand_path [lindex $positional 0]] [_token_list [dict get $opts -tables]]]
    if {$written eq {} && [last_error_cmd] ne {}} {
        error [last_error_cmd]
    }
    return [split $written \n]
}
register_command_help write_report_csv \
    "write_report_csv \[-tables <tokens>\] <directory> \[-help\] - Writes report tables as CSV files" \
    "Writes each report table in -tables (every report table if omitted) to <directory>/<name>.csv, creating the directory and replacing existing files. The first line is Status followed by the column names, then one line per row; a value holding a comma, quote or line break is quoted. Returns the paths written." \
    {
        {-tables {type str required 0 description {Report table tokens, e.g. report_table:drc - every table if omitted}}}
        {<directory> {type file required 1 description {Directory to write the CSV files into}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc read_db {args} {
    _return_usage_if_help read_db $args
    lassign [::db_command_args read_db $args] filename with_session
    return [read_db_cmd $filename $with_session]
}
register_command_help read_db \
    "read_db <filename> \[-no_session\] \[-help\] - Loads a native .led database file into an empty session" \
    "Loads a database file written by write_db. Only works in an empty session (before anything is read or created). A file written by an older Layout Engine loads too: fields added or removed since are matched by name, and anything dropped is printed as a warning. Restores the session saved with it (the open view, viewport and layer/purpose/filter visibility) unless -no_session is given. Clears undo/redo. Returns 0 on success, nonzero on an error (the details are printed)." \
    {
        {<filename> {type file required 1 description {.led file to read}}}
        {-no_session {type flag required 0 description {Load the database only, ignoring its saved session}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc db_info {args} {
    _return_usage_if_help db_info $args
    if {[llength $args] != 1} {
        error "db_info: expected exactly one <filename> argument, got \"$args\""
    }
    set text [db_info_cmd [_expand_path [lindex $args 0]]]
    if {[string match "error: *" $text]} {
        error "db_info: [string range $text 7 end]"
    }
    return $text
}
register_command_help db_info \
    "db_info <filename> \[-help\] - Describes a native .led database file without loading it" \
    "Returns a description of a database file written by write_db: its schema version, whether it matches this build's schema, the extensions whose objects it holds, the migrations loading it would run, and how many objects of each class it holds." \
    {
        {<filename> {type file required 1 description {.led file to describe}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc migrate_db {args} {
    _return_usage_if_help migrate_db $args
    if {[llength $args] != 2} {
        error "migrate_db: expected <in> and <out> filenames, got \"$args\""
    }
    set text [migrate_db_cmd [_expand_path [lindex $args 0]] [_expand_path [lindex $args 1]]]
    if {[string match "error: *" $text]} {
        error "migrate_db: [string range $text 7 end]"
    }
    return $text
}
register_command_help migrate_db \
    "migrate_db <in> <out> \[-help\] - Rewrites a native .led database file with this build's schema" \
    "Loads a database file written by any earlier version, runs the migrations it needs (db_info lists them) and writes it to <out> with this build's schema, keeping its saved session. The current session's database is not touched. <out> may be <in>: it is replaced only once the new file is complete. Returns a summary, including anything the migration dropped." \
    {
        {<in> {type file required 1 description {.led file to read}}}
        {<out> {type file required 1 description {.led file to write}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

rename ::source ::_source_real
# `args`, not a fixed `{path}`, and forwarded through as-is (not just
# `path`) - Tcl's own standard library autoloading calls the real
# `source` with its own extra flags (e.g. `source -encoding utf-8
# <path>`, `tclIndex`'s own auto_index entry for `history` and every
# other not-yet-loaded core library command), and a fixed single-`path`
# signature broke every one of those the moment this wrapper's own
# `-help` support was added - `history` (a real user-visible regression,
# not a naming collision with this project's own unrelated
# command_history recall log) surfaced this first, but the bug would
# have hit any other autoloaded stdlib proc too.
proc source {args} {
    _return_usage_if_help source $args
    return [uplevel 1 [linsert $args 0 _source_real]]
}
register_command_help source \
    "source <path> \[-help\] - Evaluates a Tcl script file" \
    "Runs a Tcl script file, as Tcl's own source does. Returns the result of the script's last command." \
    {
        {<path> {type file required 1 description {Tcl script file to evaluate}}}
    }

proc dump_png { path } {
    _return_usage_if_help dump_png [list $path]
    if {[dump_png_cmd [_expand_path $path]] != 0} {
        error "dump_png: failed to write PNG to \"$path\""
    }
    return ""
}
register_command_help dump_png \
    "dump_png <path> \[-help\] - Writes the current render as a PNG file" \
    "Renders the current view and writes it as a PNG with a transparent background, at the viewport size (see set_viewport_size) - no GUI needed." \
    {
        {<path> {type file required 1 description {Output PNG file path}}}
    }

# --- get_<type> ---
#
# `get_<type> [<name-expr>...] [-of <parent-token>...] [-filter <expr>]
# [-help]` - one shared shape across every object type. parse_get_args
# tokenizes a proc's own `args` into that shape; each has_name_expr=0
# type (Abstract/TerminalPort/Obstruction/Shape - none have a name field)
# rejects a bare positional token
# instead of silently ignoring it. `-of`'s own value is one token or a Tcl
# list of them (_token_list) -
# `-of design:A` and `-of {design:A design:B}` both work, the latter OR'd.
# An empty list is an error (except with -help): `-of [get_instances nope]`
# names nothing to search within, and isn't the default scope either.
# `flags` lists a command's own extra boolean flags (`-leaf`), each a key
# of the result without its dash, 1 when given.
proc parse_get_args {cmd_name args_list has_name_expr {flags {}}} {
    set name_exprs {}
    set of_tokens {}
    set of_empty 0
    set filter {}
    set help 0
    set given {}
    foreach flag $flags {
        dict set given [string range $flag 1 end] 0
    }

    set i 0
    set n [llength $args_list]
    while {$i < $n} {
        set token [lindex $args_list $i]
        if {$token eq "-help"} {
            set help 1
            incr i
        } elseif {$token eq "-of"} {
            if {$i + 1 >= $n} {
                error "$cmd_name: -of requires a value"
            }
            set given_tokens [_token_list [lindex $args_list [expr {$i + 1}]]]
            if {[llength $given_tokens] == 0} {
                set of_empty 1
            }
            lappend of_tokens {*}$given_tokens
            incr i 2
        } elseif {$token eq "-filter"} {
            if {$i + 1 >= $n} {
                error "$cmd_name: -filter requires a value"
            }
            set filter [lindex $args_list [expr {$i + 1}]]
            incr i 2
        } elseif {$token in $flags} {
            dict set given [string range $token 1 end] 1
            incr i
        } elseif {[string index $token 0] eq "-"} {
            error "$cmd_name: unknown flag $token"
        } else {
            if {!$has_name_expr} {
                error "$cmd_name: this object type has no name - only -of/-filter/-help are valid"
            }
            lappend name_exprs $token
            incr i
        }
    }

    if {$of_empty && !$help} {
        error "$cmd_name: the -of list is empty - give it at least one object, or leave -of out to search the default scope"
    }
    return [dict merge [dict create name_exprs $name_exprs of_tokens $of_tokens filter $filter help $help] $given]
}

# Every -of token must be validated against `cmd_name`'s own valid
# parent-type prefix set *before* any shim call - a wrong-type token is a
# script bug, not
# an empty-result-shaped "not found".
proc check_of_prefixes {cmd_name of_tokens prefixes} {
    foreach token $of_tokens {
        set matched 0
        foreach prefix $prefixes {
            if {[string match "${prefix}:*" $token]} {
                set matched 1
                break
            }
        }
        if {!$matched} {
            error "$cmd_name: -of only accepts [join $prefixes {: or }]: tokens (got \"$token\") - only [join $prefixes { or }] objects are valid parents for $cmd_name"
        }
    }
}

# {} (a single empty-string element) is the "axis not given" default for
# both name-expressions and -of tokens - each shim *_cmd already treats
# an empty name_expression/of_token as "skip this axis"/"use the default
# scope" (see le_tcl_shim.hpp's own "IDs" comment), so looping a
# one-element list holding that empty string through the same call path
# as a real value needs no special-casing here.
proc default_to_unset {values} {
    if {[llength $values] == 0} {
        return {{}}
    }
    return $values
}

# --- get_properties/report_properties ---
#
# property_accessors_for_token (dispatches a friendly-id token to its
# {count name value path resolves} shim functions by prefix, across
# every TCL-readable class - not just library:/design:/abstract:/
# terminal:/terminal_port:/obstruction:/shape:) and the ::property_scalars/
# ::property_hops dot-path completion tables are
# generated - see le_tcl_procs_generated.tcl and CLAUDE.md's TCL section.
# codegen writes it into the build tree on every build that needs it; never
# edit it directly.
# Tries this file's own directory first - an installed bundle keeps both
# procs files side by side, and must use its own copy even where the build
# tree still exists - then the build tree's copy (its path is compiled into
# le_tcl, which is always loaded before this file). ::le_generated_procs_path
# records which one was sourced.
set _le_generated_procs_candidates [list \
    [file join [file dirname [info script]] le_tcl_procs_generated.tcl] \
    [generated_procs_default_path_command] \
]
set _le_generated_procs_found 0
foreach _le_candidate $_le_generated_procs_candidates {
    if {$_le_candidate ne "" && [file exists $_le_candidate]} {
        source $_le_candidate
        set ::le_generated_procs_path [file normalize $_le_candidate]
        set _le_generated_procs_found 1
        break
    }
}
if {!$_le_generated_procs_found} {
    error "le_tcl_procs_generated.tcl not found (tried: [join $_le_generated_procs_candidates {, }])"
}
unset _le_generated_procs_candidates _le_candidate _le_generated_procs_found

# property_accessors_for_token's shim functions for `token`, erroring when
# it names no object rather than reading every property as "".
proc resolved_property_accessors {command token} {
    set accessors [property_accessors_for_token $token]
    if {![[lindex $accessors 4] $token]} {
        error "$command: \"$token\" names no object (a name resolves within the current schematic or layout)"
    }
    return $accessors
}

# All properties for one token, as a dict - the shared building block
# behind both get_properties and report_properties.
proc properties_for_token {token {command get_properties}} {
    lassign [resolved_property_accessors $command $token] count_cmd name_cmd value_cmd
    set result {}
    set n [$count_cmd $token]
    for {set i 0} {$i < $n} {incr i} {
        dict set result [$name_cmd $token $i] [$value_cmd $token $i]
    }
    return $result
}

# `tokens`/`property_names` each independently collapse from "a list" to
# "one value" when they hold exactly one element - Tcl can't otherwise
# distinguish a single bare token/name from a one-element list of them
# (`terminal:IN0` literal and a one-match [get_terminals] result are
# structurally identical), so this is the only rule that can match every
# one of these cases:
#   get_properties [get_terminals]              -> list of dicts (many tokens)
#   get_properties terminal:IN0 .name           -> scalar (one token, one name)
#   get_properties terminal:IN0 {.name .direction} -> flat list (one token, many names)
#   get_properties [get_terminals] {.name .direction} -> list of flat lists
#
# Each requested property name is a dotted path (`.name`, or chained
# through a hop like `.terminal.name` - src/database/filter.hpp's
# parse_property_path/resolve_property_path grammar, the same one -filter
# expressions already use for their own field paths) resolved via the
# token's own *_property_path shim function - always through this path
# mechanism, even for a plain single-segment name, rather than a separate
# dict-lookup fast path, so chained and unchained lookups behave
# identically. A path that fails to parse or names an unrecognized
# field/hop resolves to "", as does a valid path with no data for this
# object (e.g. a list hop with no elements); a path ending on a hop to
# objects gives their tokens as a list. property_path_failed tells
# the two apart, and last_error_cmd gives the reason.
proc get_properties {tokens {property_names {}}} {
    # Only a single word is compared: a long list has no string yet.
    if {[llength $tokens] == 1} {
        _return_usage_if_help get_properties $tokens
    }
    _return_usage_if_help get_properties $property_names
    set token_list [_token_list $tokens]
    set single_token [expr {[llength $token_list] == 1}]

    set results {}
    foreach token $token_list {
        if {[llength $property_names] == 0} {
            lappend results [properties_for_token $token]
        } else {
            lassign [resolved_property_accessors get_properties $token] count_cmd name_cmd value_cmd path_cmd
            set values {}
            foreach path $property_names {
                set value [$path_cmd $token $path]
                if {[property_path_failed]} {
                    error "get_properties: invalid property path \"$path\" for \"$token\": [last_error_cmd]"
                }
                lappend values $value
            }
            if {[llength $property_names] == 1} {
                lappend results [lindex $values 0]
            } else {
                lappend results $values
            }
        }
    }

    if {$single_token} {
        return [lindex $results 0]
    }
    return $results
}
register_command_help get_properties \
    "get_properties <tokens> ?property_names? \[-help\] - Reads one or more dotted property paths from one or more friendly-id tokens" \
    "Returns the properties of one or more objects: all of them, or the ones named (e.g. .name, or a chained path such as .terminal.name). A path ending on a reference or list gives the tokens of the objects it reaches (e.g. .wires, or .wires.layer for every wire's layer); a field after them gives its value on each of those objects, in order (e.g. .wires.width), a list field a list per object. One object and one property give a single value; otherwise a list. Fails on a token that names no object. See man get_properties." \
    {
        {<tokens> {type token... required 1 description {An object's token, or a list of them (e.g. the result of get_terminals)}}}
        {<property_names> {type str... required 0 description {A property path such as .name, or a list of them - every property if omitted}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# A property value as report_properties prints it: a list of more than
# ten numbers shows its first ten and its length.
proc _report_value {value} {
    if {[catch {llength $value} count] || $count <= 10} {
        return $value
    }
    foreach item $value {
        if {![string is double -strict $item]} {
            return $value
        }
    }
    return "[lrange $value 0 9] ... ($count values)"
}

# Pretty-prints every property of every token to stdout, one block per
# token, names padded (within that token's own block) to align values.
proc report_properties {tokens} {
    if {[llength $tokens] == 1} {
        _return_usage_if_help report_properties $tokens
    }
    foreach token [_token_list $tokens] {
        puts $token
        set props [properties_for_token $token report_properties]
        set max_len 0
        foreach name [dict keys $props] {
            if {[string length $name] > $max_len} {
                set max_len [string length $name]
            }
        }
        dict for {name value} $props {
            puts [format "  %-*s %s" [expr {$max_len + 1}] "${name}:" [_report_value $value]]
        }
        puts ""
    }
}
register_command_help report_properties \
    "report_properties <tokens> \[-help\] - Pretty-prints every property of every token to stdout" \
    "Prints every property of each object, one aligned block per object; a list of more than ten numbers shows its first ten and its length. For a value a script can use, see get_properties." \
    {
        {<tokens> {type token... required 1 description {An object's token, or a list of them}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- Terminal (create_terminal/update_terminal are generated -
# le_tcl_procs_generated.tcl) ---

# --- TerminalPort (create_terminal_port is generated) ---

# --- Obstruction (create_obstruction is generated) ---

# --- Shape (create_shape/update_shape are generated - unify the former
# create_terminal_port_shape/create_obstruction_shape split into one
# command taking -terminal_port|-obstruction, exactly one required, and
# take their own -rects/-polygons/-paths flags directly - geometry no
# longer needs a separate add_shape_rect/_polygon/_path call after
# create_shape; remove_shape_rect/_polygon/_path below still cover
# removing one entry by index, the one thing update_shape's own
# "replace-the-whole-list" flags don't do more conveniently) ---

proc shape_rects {id} {
    _return_usage_if_help shape_rects [list $id]
    set result {}
    set n [shape_rect_count $id]
    for {set i 0} {$i < $n} {incr i} {
        lappend result [shape_rect_at $id $i]
    }
    return $result
}
register_command_help shape_rects \
    "shape_rects <id> \[-help\] - Every rect on Shape <id>, as a list of {{ll_x ll_y} {ur_x ur_y}} (microns)" \
    "Returns a shape's rects as a list of {{ll_x ll_y} {ur_x ur_y}}, in microns - the form create_shape's -rects takes." \
    {
        {<id> {type token required 1 description {A shape: token}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc shape_polygons {id} {
    _return_usage_if_help shape_polygons [list $id]
    set result {}
    set polygon_count [shape_polygon_count $id]
    for {set p 0} {$p < $polygon_count} {incr p} {
        set points {}
        set point_count [shape_polygon_point_count $id $p]
        for {set c 0} {$c < $point_count} {incr c} {
            lappend points [shape_polygon_point_at $id $p $c]
        }
        lappend result $points
    }
    return $result
}
register_command_help shape_polygons \
    "shape_polygons <id> \[-help\] - Every polygon on Shape <id>, as a list of {x y} point lists (microns)" \
    "Returns a shape's polygons as a list of point lists, each point an {x y} pair in microns - the form create_shape's -polygons takes." \
    {
        {<id> {type token required 1 description {A shape: token}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# remove_shape_rect/_polygon/_path - wrapped with the same `rename` +
# re-wrap trick read_lef/read_def use above, needed here
# purely to intercept -help before it reaches the raw command's own fixed
# 2-argument arity (id, index) and errors out. Return code/error
# semantics are untouched - still an int, 0 on success, matching
# le_remove_shape_rect/_polygon/_path's own doc comment.
rename remove_shape_rect _remove_shape_rect_cmd
proc remove_shape_rect {id args} {
    _return_usage_if_help remove_shape_rect [list $id {*}$args]
    if {[llength $args] != 1} {
        error "remove_shape_rect: expected exactly 2 arguments (id, index), got [expr {1 + [llength $args]}]"
    }
    return [_remove_shape_rect_cmd $id [lindex $args 0]]
}
register_command_help remove_shape_rect \
    "remove_shape_rect <id> <index> \[-help\] - Removes the rect at <index> from Shape <id>" \
    "Removes the rect at <index> from a shape; later rects move down one index. Returns 0, or nonzero if the shape or index doesn't exist." \
    {
        {<id> {type token required 1 description {A shape: token}}}
        {<index> {type int required 1 description {Rect index, from 0}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

rename remove_shape_polygon _remove_shape_polygon_cmd
proc remove_shape_polygon {id args} {
    _return_usage_if_help remove_shape_polygon [list $id {*}$args]
    if {[llength $args] != 1} {
        error "remove_shape_polygon: expected exactly 2 arguments (id, polygon_index), got [expr {1 + [llength $args]}]"
    }
    return [_remove_shape_polygon_cmd $id [lindex $args 0]]
}
register_command_help remove_shape_polygon \
    "remove_shape_polygon <id> <polygon_index> \[-help\] - Removes the polygon at <polygon_index> from Shape <id>" \
    "Removes the polygon at <polygon_index> from a shape; later polygons move down one index. Returns 0, or nonzero if the shape or index doesn't exist." \
    {
        {<id> {type token required 1 description {A shape: token}}}
        {<polygon_index> {type int required 1 description {Polygon index, from 0}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

rename remove_shape_path _remove_shape_path_cmd
proc remove_shape_path {id args} {
    _return_usage_if_help remove_shape_path [list $id {*}$args]
    if {[llength $args] != 1} {
        error "remove_shape_path: expected exactly 2 arguments (id, path_index), got [expr {1 + [llength $args]}]"
    }
    return [_remove_shape_path_cmd $id [lindex $args 0]]
}
register_command_help remove_shape_path \
    "remove_shape_path <id> <path_index> \[-help\] - Removes the path at <path_index> from Shape or Wire <id>" \
    "Removes the path at <path_index> from a shape or wire; later paths move down one index. Returns 0, or nonzero if the shape or index doesn't exist." \
    {
        {<id> {type token required 1 description {A shape: or wire: token}}}
        {<path_index> {type int required 1 description {Path index, from 0}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- shape_* operations ---
#
# Every operation works on each input Shape's or Wire's own merged area (its
# rects, polygons and stroked paths together). New Shapes go to the current
# Abstract/Layout's free-standing shapes (Abstract/Layout.free_shapes -
# never written by write_lef/write_def) unless -parent names somewhere
# else.

# Parses a shape_* command's arguments: every non-flag argument is a shape
# or wire token or a *list* of them - so [get_selection]/[get_shapes ...] can be
# passed straight in - flattened in order into the returned dict's `shapes`.
# `flags` maps each allowed -flag to its default value.
proc _parse_shape_op_args {name arglist flags} {
    set opts $flags
    set shapes {}
    set i 0
    set n [llength $arglist]
    while {$i < $n} {
        set arg [lindex $arglist $i]
        if {[dict exists $flags $arg]} {
            incr i
            if {$i >= $n} {
                error "$name: $arg requires a value"
            }
            dict set opts $arg [lindex $arglist $i]
        } elseif {[string index $arg 0] eq "-"} {
            error "$name: unknown option \"$arg\""
        } else {
            set shapes [concat $shapes $arg]
        }
        incr i
    }
    dict set opts shapes $shapes
    return $opts
}

proc _require_shapes {name opts} {
    if {[llength [dict get $opts shapes]] == 0} {
        error "$name: expected at least one shape token"
    }
}

proc _require_number {name flag value} {
    if {![string is double -strict $value]} {
        error "$name: $flag expects a number, got \"$value\""
    }
}

# Maps a creating shape_*_cmd's own status to the new shape tokens, or to
# a specific error - see le_tcl_shim.hpp's own shape_* comment.
proc _finish_shape_op {name count} {
    switch -- $count {
        -2 {
            error "$name: unknown -layer token"
        }
        -3 {
            error "$name: -parent must name an existing abstract, layout, obstruction, terminal_port, route, blockage or physical_port_segment"
        }
    }
    if {$count < 0} {
        error "$name: [last_error_cmd]"
    }
    return [shape_op_results_cmd $count]
}

proc shape_copy {args} {
    _return_usage_if_help shape_copy $args
    set opts [_parse_shape_op_args shape_copy $args {-layer "" -parent ""}]
    _require_shapes shape_copy $opts
    if {[dict get $opts -layer] eq ""} {
        error "shape_copy: -layer is required"
    }
    return [_finish_shape_op shape_copy [shape_copy_cmd [join [dict get $opts shapes]] [dict get $opts -layer] [dict get $opts -parent]]]
}
register_command_help shape_copy \
    "shape_copy <shapes> -layer <token> \[-parent <token>\] \[-help\] - Copies shapes onto another layer" \
    "Creates one new Shape per input shape, with the same geometry, on -layer. The originals are untouched. New Shapes go to the current Abstract/Layout's free-standing shapes (not written by write_lef/write_def) unless -parent names an abstract, layout, obstruction, terminal_port, route, blockage or physical_port_segment to add them to. Returns the new shape tokens." \
    {
        {<shapes> {type token... required 1 description {Shape or wire tokens, or lists of them (e.g. [get_selection])}}}
        {-layer {type token required 1 description {The layer to copy onto, or debug for the debug layer}}}
        {-parent {type token required 0 description {Where the new Shapes go - defaults to the current Abstract/Layout's free-standing shapes}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc shape_change_layer {args} {
    _return_usage_if_help shape_change_layer $args
    set opts [_parse_shape_op_args shape_change_layer $args {-layer ""}]
    _require_shapes shape_change_layer $opts
    set layer [dict get $opts -layer]
    if {$layer eq ""} {
        error "shape_change_layer: -layer is required"
    }
    set count [shape_change_layer_cmd [join [dict get $opts shapes]] $layer]
    if {$count == -2} {
        error "shape_change_layer: unknown -layer token"
    }
    if {$count < 0} {
        error "shape_change_layer: [last_error_cmd]"
    }
    return [dict get $opts shapes]
}
register_command_help shape_change_layer \
    "shape_change_layer <shapes> -layer <token> \[-help\] - Changes the layer of shapes" \
    "Puts each shape onto -layer in place (its geometry, position and owner are unchanged); -layer debug puts it on the debug layer (drawn on top of everything in light blue). All-or-nothing: an unknown shape changes nothing. Undoable. Returns the same shape tokens." \
    {
        {<shapes> {type token... required 1 description {Shape or wire tokens, or lists of them (e.g. [get_selection])}}}
        {-layer {type token required 1 description {The layer to move onto, or debug for the debug layer}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# Matches le::BooleanOp: 0=Or, 1=And, 2=Not (a minus b).
proc _shape_boolean {name op arglist} {
    _return_usage_if_help $name $arglist
    set opts [_parse_shape_op_args $name $arglist {-with "" -layer "" -parent ""}]
    _require_shapes $name $opts
    if {[llength [dict get $opts -with]] == 0} {
        error "$name: -with requires at least one shape token"
    }
    return [_finish_shape_op $name [shape_boolean_cmd [join [dict get $opts shapes]] [join [dict get $opts -with]] $op \
        [dict get $opts -layer] [dict get $opts -parent]]]
}

proc shape_or {args} {
    return [_shape_boolean shape_or 0 $args]
}
proc shape_and {args} {
    return [_shape_boolean shape_and 1 $args]
}
proc shape_not {args} {
    return [_shape_boolean shape_not 2 $args]
}
foreach {name what} {
    shape_or {the union of both groups}
    shape_and {the overlap of the two groups}
    shape_not {the first group minus the -with group}
} {
    register_command_help $name \
        "$name <shapes> -with <shapes> \[-layer <token>\] \[-parent <token>\] \[-help\] - Boolean [string toupper [string range $name 6 end]] of two shape groups" \
        "Creates one new Shape holding $what, merging every shape within each group first. It goes on the first input shape's own layer unless -layer is given. A region with holes comes back as exact rects (a polygon can't hold a hole). An empty result creates nothing and returns an empty list. New Shapes go to the current Abstract/Layout's free-standing shapes unless -parent says otherwise (see shape_copy). Returns the new shape tokens." \
        {
            {<shapes> {type token... required 1 description {The first group - shape tokens, or lists of them}}}
            {-with {type token... required 1 description {The second group - a list of shape tokens}}}
            {-layer {type token required 0 description {Layer for the result (or debug for the debug layer) - defaults to the first input shape's own}}}
            {-parent {type token required 0 description {Where the new Shape goes - defaults to the current Abstract/Layout's free-standing shapes}}}
            {-help {type flag required 0 description {Show this usage message and return immediately}}}
        }
}

proc shape_to_polygon {args} {
    _return_usage_if_help shape_to_polygon $args
    set opts [_parse_shape_op_args shape_to_polygon $args {-layer "" -parent ""}]
    _require_shapes shape_to_polygon $opts
    return [_finish_shape_op shape_to_polygon [shape_to_polygon_cmd [join [dict get $opts shapes]] [dict get $opts -layer] [dict get $opts -parent]]]
}
register_command_help shape_to_polygon \
    "shape_to_polygon <shapes> \[-layer <token>\] \[-parent <token>\] \[-help\] - Converts shapes to polygons" \
    "Creates one new polygon-only Shape per input shape, covering its merged area. A region with holes is split into exact rectangular polygons (a polygon can't hold a hole). Each goes on its input's own layer unless -layer is given; see shape_copy for -parent. Returns the new shape tokens." \
    {
        {<shapes> {type token... required 1 description {Shape or wire tokens, or lists of them}}}
        {-layer {type token required 0 description {Layer for the results (or debug for the debug layer) - defaults to each input's own}}}
        {-parent {type token required 0 description {Where the new Shapes go - defaults to the current Abstract/Layout's free-standing shapes}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc shape_to_rects {args} {
    _return_usage_if_help shape_to_rects $args
    set opts [_parse_shape_op_args shape_to_rects $args {-direction horizontal -layer "" -parent ""}]
    _require_shapes shape_to_rects $opts
    switch -- [dict get $opts -direction] {
        horizontal { set vertical 0 }
        vertical { set vertical 1 }
        default { error "shape_to_rects: -direction must be horizontal or vertical" }
    }
    return [_finish_shape_op shape_to_rects [shape_to_rects_cmd [join [dict get $opts shapes]] $vertical [dict get $opts -layer] [dict get $opts -parent]]]
}
register_command_help shape_to_rects \
    "shape_to_rects <shapes> \[-direction horizontal|vertical\] \[-layer <token>\] \[-parent <token>\] \[-help\] - Converts shapes to rects" \
    "Creates one new rect-only Shape per input shape, fracturing its merged area into non-overlapping rects: -direction horizontal (the default) cuts with horizontal lines, giving horizontal strips; vertical gives vertical strips. Exact for axis-aligned geometry; a diagonal edge is over-covered by its strip's bounding box. Each goes on its input's own layer unless -layer is given; see shape_copy for -parent. Returns the new shape tokens." \
    {
        {<shapes> {type token... required 1 description {Shape or wire tokens, or lists of them}}}
        {-direction {type str required 0 description {horizontal (default) or vertical fracturing}}}
        {-layer {type token required 0 description {Layer for the results (or debug for the debug layer) - defaults to each input's own}}}
        {-parent {type token required 0 description {Where the new Shapes go - defaults to the current Abstract/Layout's free-standing shapes}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc shape_bbox {args} {
    _return_usage_if_help shape_bbox $args
    set opts [_parse_shape_op_args shape_bbox $args {}]
    _require_shapes shape_bbox $opts
    set box [shape_bbox_cmd [join [dict get $opts shapes]]]
    if {$box eq ""} {
        error "shape_bbox: [last_error_cmd]"
    }
    return $box
}
register_command_help shape_bbox \
    "shape_bbox <shapes> \[-help\] - Returns the bounding box of shapes" \
    "Returns the bounding box of every given shape together as a Rect, {{llx lly} {urx ury}} in microns - the same form -bbox/-rects flags and zoom_area take (zoom_area \[shape_bbox ...\]). Creates nothing." \
    {
        {<shapes> {type token... required 1 description {Shape or wire tokens, or lists of them}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc shape_size {args} {
    _return_usage_if_help shape_size $args
    set opts [_parse_shape_op_args shape_size $args {-by "" -x "" -y "" -layer "" -parent ""}]
    _require_shapes shape_size $opts
    set by [dict get $opts -by]
    if {$by ne ""} {
        _require_number shape_size -by $by
    } else {
        set by 0
    }
    set dx [expr {[dict get $opts -x] ne "" ? [dict get $opts -x] : $by}]
    set dy [expr {[dict get $opts -y] ne "" ? [dict get $opts -y] : $by}]
    _require_number shape_size -x $dx
    _require_number shape_size -y $dy
    return [_finish_shape_op shape_size [shape_size_cmd [join [dict get $opts shapes]] $dx $dy [dict get $opts -layer] [dict get $opts -parent]]]
}
register_command_help shape_size \
    "shape_size <shapes> \[-by <um>\] \[-x <um>\] \[-y <um>\] \[-layer <token>\] \[-parent <token>\] \[-help\] - Grows or shrinks shapes" \
    "Creates one new Shape per input shape: its merged area grown (positive) or shrunk (negative) by -x microns in X and -y in Y (-by sets both; an explicit -x/-y overrides it). Exact for axis-aligned geometry with any X/Y amounts; other geometry only supports equal X and Y. A shape shrunk away entirely creates nothing. Each goes on its input's own layer unless -layer is given; see shape_copy for -parent. Returns the new shape tokens." \
    {
        {<shapes> {type token... required 1 description {Shape or wire tokens, or lists of them}}}
        {-by {type um required 0 description {Grow (positive) or shrink (negative) by this in both X and Y, in microns}}}
        {-x {type um required 0 description {Grow/shrink in X, in microns - overrides -by}}}
        {-y {type um required 0 description {Grow/shrink in Y, in microns - overrides -by}}}
        {-layer {type token required 0 description {Layer for the results (or debug for the debug layer) - defaults to each input's own}}}
        {-parent {type token required 0 description {Where the new Shapes go - defaults to the current Abstract/Layout's free-standing shapes}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc shape_path {args} {
    _return_usage_if_help shape_path $args
    set opts [_parse_shape_op_args shape_path $args {-width "" -layer "" -parent ""}]
    _require_shapes shape_path $opts
    set width [dict get $opts -width]
    if {$width eq ""} {
        error "shape_path: -width is required"
    }
    _require_number shape_path -width $width
    return [_finish_shape_op shape_path [shape_path_cmd [join [dict get $opts shapes]] $width [dict get $opts -layer] [dict get $opts -parent]]]
}
register_command_help shape_path \
    "shape_path <shapes> -width <um> \[-layer <token>\] \[-parent <token>\] \[-help\] - Creates paths along shape outlines" \
    "Creates one new path-only Shape per input shape: a closed path of -width microns along the outline of its merged rects/polygons (and around any holes), plus each of its own paths' centerlines re-stroked at -width. Each goes on its input's own layer unless -layer is given; see shape_copy for -parent. Returns the new shape tokens." \
    {
        {<shapes> {type token... required 1 description {Shape or wire tokens, or lists of them}}}
        {-width {type um required 1 description {Path width, in microns}}}
        {-layer {type token required 0 description {Layer for the results (or debug for the debug layer) - defaults to each input's own}}}
        {-parent {type token required 0 description {Where the new Shapes go - defaults to the current Abstract/Layout's free-standing shapes}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- GUI (Dear ImGui prototype - see src/gui/le_gui.hpp) ---

# Requests that le_shell's own dedicated GUI thread open a window showing
# this session's current view - fire-and-forget (request_show_gui_cmd
# just sets a flag and returns), so the console prompt keeps working
# immediately, not blocked on the window actually appearing. A no-op if
# running under a caller (e.g. a test harness) with no such thread
# polling for the request - the flag is simply never consumed, and this
# command still returns successfully either way.
proc show_gui {args} {
    _return_usage_if_help show_gui $args
    if {[info exists ::le_shell_batch]} {
        error "show_gui: not available in a batch script - run le_shell without a script for the GUI"
    }
    request_show_gui_cmd
    puts "show_gui: opening window..."
}
register_command_help show_gui \
    "show_gui \[-help\] - Opens a window showing this session's current view" \
    "Opens a window showing the session's current view. It shares the session - the mouse and keyboard there act on the same design as the console. Returns at once. Interactive le_shell only - an error in a batch script." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc close_gui {args} {
    _return_usage_if_help close_gui $args
    if {[info exists ::le_shell_batch]} {
        error "close_gui: not available in a batch script - run le_shell without a script for the GUI"
    }
    request_close_gui_cmd
    return ""
}
register_command_help close_gui \
    "close_gui \[-help\] - Closes the GUI window, leaving le_shell running" \
    "Closes the window show_gui opened, without asking - nothing is lost, and show_gui reopens it. The window's own close button instead asks whether to close the window or exit. Interactive le_shell only - an error in a batch script." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc unsaved_changes {args} {
    _return_usage_if_help unsaved_changes $args
    set result {}
    if {[has_unsaved_database_changes_cmd]} {
        lappend result design
    }
    if {[has_unsaved_settings_cmd]} {
        lappend result settings
    }
    return $result
}
register_command_help unsaved_changes \
    "unsaved_changes \[-help\] - Lists what has changed since it was last saved: design and/or settings" \
    "Returns what has changed since it was last saved: \"design\" if the design has changed since the last write_db or read_db (reading LEF/DEF/Verilog counts, and write_def/write_lef don't save it), and \"settings\" if settings differ from the last save_settings or load_settings. Empty if nothing is unsaved. le_shell asks before exiting when it isn't." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc shape_paths {id} {
    _return_usage_if_help shape_paths [list $id]
    set result {}
    set path_count [shape_path_count $id]
    for {set p 0} {$p < $path_count} {incr p} {
        set points {}
        set point_count [shape_path_point_count $id $p]
        for {set c 0} {$c < $point_count} {incr c} {
            lappend points [shape_path_point_at $id $p $c]
        }
        lappend result [list [shape_path_width_um $id $p] $points]
    }
    return $result
}
register_command_help shape_paths \
    "shape_paths <id> \[-help\] - Every path on Shape <id>, as a list of {width {{x y} ...}} (microns)" \
    "Returns a shape's paths as a list of {width {{x y} {x y} ...}}, in microns - the form create_shape's -paths takes." \
    {
        {<id> {type token required 1 description {A shape: token}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_hierarchy_depth { depth } {
    _return_usage_if_help set_hierarchy_depth [list $depth]
    set_hierarchy_depth_command $depth
}
register_command_help set_hierarchy_depth \
    "set_hierarchy_depth <depth> \[-help\] - Sets the visible hierarchy depth" \
    "Sets how many levels of placed designs the layout view draws in full; deeper placements are drawn as their cells' abstracts." \
    {
        {<depth> {type int required 1 description {The hierarchy depth, 1 or larger}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_flightline_max_fanout { max_fanout } {
    _return_usage_if_help set_flightline_max_fanout [list $max_fanout]
    if {![string is integer -strict $max_fanout] || $max_fanout < 0} {
        error "set_flightline_max_fanout: expected a non-negative integer, got \"$max_fanout\""
    }
    set_flightline_max_fanout_command $max_fanout
    return ""
}
register_command_help set_flightline_max_fanout \
    "set_flightline_max_fanout <max_fanout> \[-help\] - Sets the flightline fanout limit" \
    "Sets the flightline fanout limit - a net connecting more than <max_fanout> pins besides the selected one (e.g. a clock or reset net) draws no flightlines. 0 means no limit; 10 by default." \
    {
        {<max_fanout> {type int required 1 description {The fanout limit, 0 for none}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_flightline_max_fanout {args} {
    _return_usage_if_help get_flightline_max_fanout $args
    return [get_flightline_max_fanout_command]
}
register_command_help get_flightline_max_fanout \
    "get_flightline_max_fanout \[-help\] - Returns the flightline fanout limit" \
    "Returns the flightline fanout limit (0 means no limit)." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_undo_limit { limit } {
    _return_usage_if_help set_undo_limit [list $limit]
    if {![string is integer -strict $limit] || $limit < 0} {
        error "set_undo_limit: expected a non-negative integer, got \"$limit\""
    }
    set_undo_limit_command $limit
    return ""
}
register_command_help set_undo_limit \
    "set_undo_limit <limit> \[-help\] - Sets how many commands undo can step back through" \
    "Sets how many commands undo can step back through. Older steps are forgotten, now and as new commands run, so the memory each holds (a copy of everything it changed) is freed. 0 keeps none; 200 by default." \
    {
        {<limit> {type int required 1 description {The number of undo steps to keep}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_undo_limit {args} {
    _return_usage_if_help get_undo_limit $args
    return [get_undo_limit_command]
}
register_command_help get_undo_limit \
    "get_undo_limit \[-help\] - Returns how many commands undo can step back through" \
    "Returns how many commands undo can step back through - see set_undo_limit." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- Settings (the Settings panel's own values, and the JSON file they
# save to/load from) ---

proc set_grid_spacing {args} {
    _return_usage_if_help set_grid_spacing $args
    array set opts {-minor 0 -major 0}
    foreach {flag value} $args {
        if {![info exists opts($flag)]} {
            error "set_grid_spacing: unknown flag $flag"
        }
        if {![string is double -strict $value] || $value <= 0} {
            error "set_grid_spacing: $flag expects a positive number of microns, got \"$value\""
        }
        set opts($flag) $value
    }
    set_grid_spacing_um_command $opts(-minor) $opts(-major)
    return ""
}
register_command_help set_grid_spacing \
    "set_grid_spacing \[-minor <um>\] \[-major <um>\] \[-help\] - Sets the minor/major grid spacing in microns" \
    "Sets the background grid spacing in microns - the minor grid is also what drawing, Move and Resize snap to. An omitted flag leaves that spacing unchanged. Before any technology is read the value is held and applied once one is." \
    {
        {-minor {type double required 0 description {Minor grid spacing, in microns}}}
        {-major {type double required 0 description {Major grid spacing, in microns}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_grid_spacing {args} {
    _return_usage_if_help get_grid_spacing $args
    return [get_grid_spacing_um_command [expr {[lsearch -exact $args "-major"] >= 0}]]
}
register_command_help get_grid_spacing \
    "get_grid_spacing \[-major\] \[-help\] - Returns the minor (or major) grid spacing in microns" \
    "Returns the minor grid spacing in microns, or the major one with -major; -1 if it isn't known yet (no technology read and none set)." \
    {
        {-major {type flag required 0 description {Return the major grid spacing instead}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_confirm_overwrite {value} {
    _return_usage_if_help set_confirm_overwrite [list $value]
    if {![string is boolean -strict $value]} {
        error "set_confirm_overwrite: expected true or false, got \"$value\""
    }
    set_confirm_overwrite_command [expr {$value ? 1 : 0}]
    return ""
}
register_command_help set_confirm_overwrite \
    "set_confirm_overwrite <true|false> \[-help\] - Sets whether the GUI asks before a Save overwrites a design file" \
    "Sets whether the GUI asks for confirmation before File > Save (or the exit dialog's Save) overwrites an existing design file. True by default; saved with the settings." \
    {
        {<true|false> {type bool required 1 description {true to ask before overwriting, false to save straight away}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_schematic_register_split {args} {
    _return_usage_if_help set_schematic_register_split $args
    if {[llength $args] != 1} {
        error "set_schematic_register_split: expected one list of clock, set and reset, got \"$args\""
    }
    set nets [lindex $args 0]
    foreach net $nets {
        if {$net ni {clock set reset}} {
            error "set_schematic_register_split: expected clock, set or reset, got \"$net\""
        }
    }
    set_schematic_register_split_command [expr {"clock" in $nets}] [expr {"set" in $nets}] [expr {"reset" in $nets}]
    return ""
}
register_command_help set_schematic_register_split \
    "set_schematic_register_split <nets> \[-help\] - Sets what keeps the bits of a register apart when schematic_collapse groups them" \
    "schematic_collapse makes the registers that are bits of one bus one symbol. By default their clock, set and reset may be on different nets: the symbol then has a pin for each net, named by the bits on it. With any of clock (a latch's enable too), set and reset in <nets>, bits with that pin on different nets are symbols of their own. What is collapsed already doesn't change. Saved with the settings." \
    {
        {<nets> {type str... required 1 description {A list of clock, set and reset; {} for none}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_schematic_register_split {args} {
    _return_usage_if_help get_schematic_register_split $args
    return [get_schematic_register_split_command]
}
register_command_help get_schematic_register_split \
    "get_schematic_register_split \[-help\] - Returns what keeps the bits of a register apart when schematic_collapse groups them" \
    "Returns the list of clock, set and reset that set_schematic_register_split has set; empty by default." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc _theme_names {} {
    set names {}
    for {set i 0} {$i < [theme_count_command]} {incr i} {
        lappend names [theme_name_command $i]
    }
    return $names
}

proc set_theme {name} {
    _return_usage_if_help set_theme [list $name]
    if {[set_theme_command $name] != 0} {
        error "set_theme: unknown theme \"$name\" - expected one of [_theme_names]"
    }
    return ""
}
register_command_help set_theme \
    "set_theme <name> \[-help\] - Sets the GUI color theme" \
    "Sets the GUI color theme - the window background and the accent color of buttons, tabs and headers: gray (the default), blue, teal, green, brown, red, purple or plum. Saved with the settings." \
    {
        {<name> {type str required 1 description {One of gray, blue, teal, green, brown, red, purple, plum}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_theme {args} {
    _return_usage_if_help get_theme $args
    if {[lsearch -exact $args "-all"] >= 0} {
        return [_theme_names]
    }
    return [get_theme_command]
}
register_command_help get_theme \
    "get_theme \[-all\] \[-help\] - Returns the GUI color theme's name, or with -all every theme's" \
    "Returns the GUI color theme's name, or with -all the list of every theme set_theme accepts, the default first." \
    {
        {-all {type flag required 0 description {Return every theme name instead}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_confirm_overwrite {args} {
    _return_usage_if_help get_confirm_overwrite $args
    return [get_confirm_overwrite_command]
}
register_command_help get_confirm_overwrite \
    "get_confirm_overwrite \[-help\] - Returns whether the GUI asks before a Save overwrites a design file" \
    "Returns true if the GUI asks before a Save overwrites an existing design file, else false." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_ruler_label_size {px} {
    _return_usage_if_help set_ruler_label_size [list $px]
    set_ruler_label_size_command $px
    return ""
}
register_command_help set_ruler_label_size \
    "set_ruler_label_size <px> \[-help\] - Sets the ruler label font size" \
    "Sets the on-screen font size (pixels) of ruler labels. 11 by default; values <= 0 are ignored." \
    {
        {<px> {type double required 1 description {Font size in pixels}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_ruler_label_size {args} {
    _return_usage_if_help get_ruler_label_size $args
    return [get_ruler_label_size_command]
}
register_command_help get_ruler_label_size \
    "get_ruler_label_size \[-help\] - Returns the ruler label font size" \
    "Returns the ruler label font size in pixels." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_label_min_size {px} {
    _return_usage_if_help set_label_min_size [list $px]
    set_label_min_size_command $px
    return ""
}
register_command_help set_label_min_size \
    "set_label_min_size <px> \[-help\] - Sets the smallest font size of shape and placement labels" \
    "Sets the smallest on-screen font size (pixels) of pin, route and placement name labels - they scale with their shapes between this and set_label_max_size's size, so they stay legible when zoomed out. 12 by default; a min above the max yields to the max; values <= 0 are ignored." \
    {
        {<px> {type double required 1 description {Font size in pixels}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_label_min_size {args} {
    _return_usage_if_help get_label_min_size $args
    return [get_label_min_size_command]
}
register_command_help get_label_min_size \
    "get_label_min_size \[-help\] - Returns the smallest font size of shape and placement labels" \
    "Returns the smallest label font size in pixels - see set_label_min_size." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_label_max_size {px} {
    _return_usage_if_help set_label_max_size [list $px]
    set_label_max_size_command $px
    return ""
}
register_command_help set_label_max_size \
    "set_label_max_size <px> \[-help\] - Sets the largest font size of shape and placement labels" \
    "Sets the largest on-screen font size (pixels) of pin, route and placement name labels - they scale with their shapes between set_label_min_size's size and this, so they don't grow without bound when zoomed in. 24 by default; values <= 0 are ignored." \
    {
        {<px> {type double required 1 description {Font size in pixels}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_label_max_size {args} {
    _return_usage_if_help get_label_max_size $args
    return [get_label_max_size_command]
}
register_command_help get_label_max_size \
    "get_label_max_size \[-help\] - Returns the largest font size of shape and placement labels" \
    "Returns the largest label font size in pixels - see set_label_max_size." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_layer_color {layer args} {
    _return_usage_if_help set_layer_color [list $layer {*}$args]
    if {[llength $args] != 1} {
        error "set_layer_color: expected exactly 2 arguments (layer, color), got [expr {1 + [llength $args]}]"
    }
    set color [lindex $args 0]
    if {[set_layer_color_command $layer $color] != 0} {
        error "set_layer_color: \"$color\" isn't a #rrggbb color"
    }
    return ""
}
register_command_help set_layer_color \
    "set_layer_color <layer> <#rrggbb> \[-help\] - Sets a layer's color" \
    "Sets the color of every purpose of <layer> (a technology layer, or a row like BOUNDARY), replacing its default palette color - the same as picking one from its swatch in the Layers panel. Saved by save_settings. A layer that doesn't exist yet takes the color once it's read. See reset_layer_color." \
    {
        {<layer> {type str required 1 description {Layer (or row) name}}}
        {<color> {type str required 1 description {Color as #rrggbb}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc reset_layer_color {layer} {
    _return_usage_if_help reset_layer_color [list $layer]
    reset_layer_color_command $layer
    return ""
}
register_command_help reset_layer_color \
    "reset_layer_color <layer> \[-help\] - Returns a layer to its default color" \
    "Drops set_layer_color's color for <layer>, returning it to its default palette color." \
    {
        {<layer> {type str required 1 description {Layer (or row) name}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_layer_color {layer} {
    _return_usage_if_help get_layer_color [list $layer]
    set color [get_layer_color_command $layer]
    if {$color eq ""} {
        error "get_layer_color: no layer or row named \"$layer\""
    }
    return $color
}
register_command_help get_layer_color \
    "get_layer_color <layer> \[-help\] - Returns a layer's color as #rrggbb" \
    "Returns the current color of <layer> (a technology layer, or a row like BOUNDARY) as #rrggbb - set_layer_color's if set, else its default." \
    {
        {<layer> {type str required 1 description {Layer (or row) name}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc save_settings {args} {
    _return_usage_if_help save_settings $args
    if {[llength $args] > 1} {
        error "save_settings: expected at most one <path>, got \"$args\""
    }
    set path [_expand_path [lindex $args 0]]
    if {[save_settings_command $path] != 0} {
        error "save_settings: [last_error_cmd]"
    }
    return ""
}
register_command_help save_settings \
    "save_settings \[<path>\] \[-help\] - Saves the settings as JSON" \
    "Saves the settings - grid spacing, font sizes, flightline fanout limit, CPUs, snap modes and layer colors - as JSON to <path>, or to ~/.layout_engine/settings.json if omitted, which le_shell loads when it starts. Settings from a newer layout_engine that this one doesn't know are kept." \
    {
        {<path> {type file required 0 description {JSON file to write - ~/.layout_engine/settings.json if omitted}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc load_settings {args} {
    _return_usage_if_help load_settings $args
    if {[llength $args] > 1} {
        error "load_settings: expected at most one <path>, got \"$args\""
    }
    set path [_expand_path [lindex $args 0]]
    if {[load_settings_command $path] != 0} {
        error "load_settings: [last_error_cmd]"
    }
    return ""
}
register_command_help load_settings \
    "load_settings \[<path>\] \[-help\] - Loads settings saved by save_settings" \
    "Loads settings written by save_settings from <path>, or ~/.layout_engine/settings.json if omitted. A file from an older layout_engine is updated to the current format; one from a newer layout_engine loads the settings this one knows, with a warning. A setting missing from the file keeps its current value; an invalid one is skipped with a warning." \
    {
        {<path> {type file required 0 description {JSON file to read - ~/.layout_engine/settings.json if omitted}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_hierarchy_depth {args} {
    _return_usage_if_help get_hierarchy_depth $args
    return [get_hierarchy_depth_command]
}
register_command_help get_hierarchy_depth \
    "get_hierarchy_depth \[-help\] - Returns the visible hierarchy depth" \
    "Returns the hierarchy depth - see set_hierarchy_depth." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_max_concurrency { max_concurrency } {
    _return_usage_if_help set_max_concurrency [list $max_concurrency]
    set_max_concurrency_command $max_concurrency
}
register_command_help set_max_concurrency \
    "set_max_concurrency <max_concurrency> \[-help\] - Sets the max number of threads the backend may use" \
    "Sets the most threads Layout Engine, its rendering and its extensions' oneTBB loops may use at once - useful to limit CPU use on machines with many cores. At least 2; 8 by default. The Settings panel's CPUs field." \
    {
        {<max_concurrency> {type int required 1 description {Most threads, at least 2}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_max_concurrency {args} {
    _return_usage_if_help get_max_concurrency $args
    return [get_max_concurrency_command]
}
register_command_help get_max_concurrency \
    "get_max_concurrency \[-help\] - Returns the max number of threads the backend may use" \
    "Returns the most threads rendering may use at once." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc set_user_units {args} {
    _return_usage_if_help set_user_units $args
    set quantities {time capacitance resistance voltage current power frequency}
    set defaults {}
    foreach quantity $quantities {
        dict set defaults -$quantity {}
    }
    set opts [_parse_options set_user_units $defaults $args]
    foreach quantity $quantities {
        set unit [dict get $opts -$quantity]
        if {$unit ne {} && [set_user_unit_command $quantity $unit] != 0} {
            error "set_user_units: [last_error_cmd]"
        }
    }
    return ""
}
register_command_help set_user_units \
    "set_user_units \[-time <unit>\] \[-capacitance <unit>\] \[-resistance <unit>\] \[-voltage <unit>\] \[-current <unit>\] \[-power <unit>\] \[-frequency <unit>\] \[-help\] - Sets the units this session uses" \
    "Sets the units this session shows, filters and takes physical quantities in (fields of type time, capacitance and so on): get_properties, report_properties, -filter, create_/update_<type> flags and the Properties panel. Stored values are SI and don't change. A unit is an SI prefix (f p n u m k M G, or none) and the quantity's symbol (s F ohm V A W Hz), e.g. ns, fF, kohm. Defaults: ns, pF, kohm, V, mA, mW, MHz. Not saved. See report_units." \
    {
        {-time {type str required 0 description {Time unit, e.g. ns or ps}}}
        {-capacitance {type str required 0 description {Capacitance unit, e.g. pF or fF}}}
        {-resistance {type str required 0 description {Resistance unit, e.g. kohm or ohm}}}
        {-voltage {type str required 0 description {Voltage unit, e.g. V or mV}}}
        {-current {type str required 0 description {Current unit, e.g. mA or uA}}}
        {-power {type str required 0 description {Power unit, e.g. mW or nW}}}
        {-frequency {type str required 0 description {Frequency unit, e.g. MHz or GHz}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc get_user_units {args} {
    _return_usage_if_help get_user_units $args
    return [get_user_units_command]
}
register_command_help get_user_units \
    "get_user_units \[-help\] - Returns the units this session uses" \
    "Returns a dict of each physical quantity (time, capacitance, resistance, voltage, current, power, frequency) and the unit this session uses for it. See set_user_units." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc report_units {args} {
    _return_usage_if_help report_units $args
    set technology {}
    if {[catch {current_technology} technology] != 0 || $technology eq {}} {
        if {[catch {lindex [get_technologies] 0} technology] != 0} {
            set technology {}
        }
    }
    if {$technology ne {}} {
        set dbu [get_properties $technology .database_units_microns]
        puts [format "  %-12s um (%s database units per um)" "length:" $dbu]
    } else {
        puts [format "  %-12s um (no technology read yet)" "length:"]
    }
    dict for {quantity unit} [get_user_units] {
        puts [format "  %-12s %s" "${quantity}:" $unit]
    }
}
register_command_help report_units \
    "report_units \[-help\] - Prints the units this session uses" \
    "Prints the units this session uses: lengths in microns (and the technology's database units per micron), and each physical quantity's unit (see set_user_units)." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# --- get_instances/get_nets/get_ports: hierarchical path override ---
#
# Overrides the three generated flat-search procs of the same name
# (sourced above from generated/tcl/le_tcl_procs_generated.tcl) - Tcl's own
# "last proc definition wins" semantics make this a real replacement, not
# a conflict. Each name-expr is checked independently: one containing "/"
# routes through the shared hierarchical resolver - the exact same one
# `link` itself uses internally (src/database/
# hierarchical_resolver.hpp) - via the new get_<type>s_by_path_cmd; a
# bare name-expr with no "/" is the plain, fully-backward-compatible flat
# glob-match case, routed through the original get_<type>s_cmd exactly as
# before (a real "/"-free single-level glob is still expressed as one
# such bare name-expr, unchanged). "**" (recursive descent - e.g.
# "get_instances top/a/b/**" lists every instance nested anywhere under
# "b", at any depth) works the same way as a mid-path or leaf glob
# segment, since it's the same shared resolver either way - a genuine
# differentiator most EDA tool TCL interfaces don't offer. A *bare* "**"
# with no "/" at all (recursive descent from the current/`-of` scope
# itself, e.g. plain "get_instances **") is routed to the path resolver
# too via an explicit `eq "**"` check alongside the "/" check below - it
# has no slash to trigger the plain heuristic, but still means "resolve
# via the hierarchical path resolver," not "a literal two-character glob
# pattern" (which would harmlessly, but wrongly, collapse to a same-level-
# only "*"). `-filter` still applies on top of a path result exactly as
# it does for a flat one.

proc get_instances {args} {
    _return_usage_if_help get_instances $args
    set parsed [parse_get_args get_instances $args 1]
    check_of_prefixes get_instances [dict get $parsed of_tokens] {schematic}
    set filter [dict get $parsed filter]

    set result {}
    foreach of_token [default_to_unset [dict get $parsed of_tokens]] {
        set of_schematic {}
        if {[string match "schematic:*" $of_token]} {
            set of_schematic $of_token
        }
        foreach name_expr [default_to_unset [dict get $parsed name_exprs]] {
            if {[string first "/" $name_expr] >= 0 || $name_expr eq "**"} {
                set count [get_instances_by_path_cmd $of_schematic $name_expr $filter]
            } else {
                set count [get_instances_cmd $of_schematic $name_expr $filter]
            }
            if {$count < 0} {
                error [last_error_cmd]
            }
            for {set i 0} {$i < $count} {incr i} {
                lappend result [get_instances_at $i]
            }
        }
    }
    return [sort_tokens_cmd $result]
}
register_command_help get_instances \
    "get_instances \[<name-expr>...\] \[-of <token>...\] \[-filter <expr>\] \[-help\] - Returns the instances of a schematic" \
    "Returns the instances matching the given names and filters - an instance being a placed design in a schematic, or a placeholder for source that couldn't be read. A name containing \"/\" is a hierarchical path: each part is a name or glob, and \"**\" matches any depth (e.g. \"top/a/b/**\" is every instance anywhere under b). An instance below the current schematic comes back as its path from it, e.g. instance:u_mid/u_leaf, once per place a path reaches it: a design placed twice gives two tokens. -filter {.full_name =~ */ICG*} matches each one's path." \
    $get_instances_options

proc get_nets {args} {
    _return_usage_if_help get_nets $args
    set parsed [parse_get_args get_nets $args 1 {-connected}]
    set filter [dict get $parsed filter]
    set result {}
    if {[dict get $parsed connected]} {
        set of_tokens [dict get $parsed of_tokens]
        if {[llength $of_tokens] == 0} {
            error "get_nets: -connected needs -of with net: tokens"
        }
        check_of_prefixes get_nets $of_tokens {net}
        foreach of_token $of_tokens {
            foreach name_expr [default_to_unset [dict get $parsed name_exprs]] {
                set count [get_connected_nets_cmd $of_token $name_expr $filter]
                if {$count < 0} {
                    error [last_error_cmd]
                }
                for {set i 0} {$i < $count} {incr i} {
                    lappend result [get_nets_at $i]
                }
            }
        }
        return [sort_tokens_cmd $result]
    }
    check_of_prefixes get_nets [dict get $parsed of_tokens] {schematic}
    foreach of_token [default_to_unset [dict get $parsed of_tokens]] {
        set of_schematic {}
        if {[string match "schematic:*" $of_token]} {
            set of_schematic $of_token
        }
        foreach name_expr [default_to_unset [dict get $parsed name_exprs]] {
            if {[string first "/" $name_expr] >= 0 || $name_expr eq "**"} {
                set count [get_nets_by_path_cmd $of_schematic $name_expr $filter]
            } else {
                set count [get_nets_cmd $of_schematic $name_expr $filter]
            }
            if {$count < 0} {
                error [last_error_cmd]
            }
            for {set i 0} {$i < $count} {incr i} {
                lappend result [get_nets_at $i]
            }
        }
    }
    return [sort_tokens_cmd $result]
}
set get_nets_options [linsert $get_nets_options end-1 {-connected {type flag required 0 description {With -of net: tokens: every net joined to them through hierarchical pins and ports, each from the current schematic}}}]
register_command_help get_nets \
    "get_nets \[<name-expr>...\] \[-of <token>...\] \[-connected\] \[-filter <expr>\] \[-help\] - Returns the nets of a schematic" \
    "Returns the nets matching the given names and filters - one net per bit of a schematic's wires. A name containing \"/\" is a hierarchical path ending at a net: each part is a name or glob, and \"**\" matches any depth (e.g. \"u_block/u_aes/address\[7\]\", or \"top/a/b/**\" for every net anywhere under b). A net below the current schematic comes back as its path from it, e.g. net:u_mid/n1, once per place a path reaches it: a design placed twice gives two tokens. With -connected, -of takes nets and the result is every segment of the electrical net each is part of, across hierarchy: get_nets -connected -of net:u_mid2/n_mid gives net:w3, net:u_mid1/out and net:u_mid2/in when those are one net." \
    $get_nets_options

proc get_ports {args} {
    _return_usage_if_help get_ports $args
    set parsed [parse_get_args get_ports $args 1]
    check_of_prefixes get_ports [dict get $parsed of_tokens] {schematic}
    set filter [dict get $parsed filter]

    set result {}
    foreach of_token [default_to_unset [dict get $parsed of_tokens]] {
        set of_schematic {}
        if {[string match "schematic:*" $of_token]} {
            set of_schematic $of_token
        }
        foreach name_expr [default_to_unset [dict get $parsed name_exprs]] {
            if {[string first "/" $name_expr] >= 0 || $name_expr eq "**"} {
                set count [get_ports_by_path_cmd $of_schematic $name_expr $filter]
            } else {
                set count [get_ports_cmd $of_schematic $name_expr $filter]
            }
            if {$count < 0} {
                error [last_error_cmd]
            }
            for {set i 0} {$i < $count} {incr i} {
                lappend result [get_ports_at $i]
            }
        }
    }
    return [sort_tokens_cmd $result]
}
register_command_help get_ports \
    "get_ports \[<name-expr>...\] \[-of <token>...\] \[-filter <expr>\] \[-help\] - Returns the ports of a schematic" \
    "Returns the ports matching the given names and filters - one port per bit of a schematic's inputs, outputs and inouts. A name containing \"/\" is a hierarchical path ending at a port: each part is a name or glob, and \"**\" matches any depth. A port below the current schematic comes back as its path from it, e.g. port:u_mid/a, once per place a path reaches it: a design placed twice gives two tokens." \
    $get_ports_options

# The generated get_pins plus -leaf.
proc get_pins {args} {
    _return_usage_if_help get_pins $args
    set parsed [parse_get_args get_pins $args 1 {-leaf}]
    set filter [dict get $parsed filter]
    set of_tokens [dict get $parsed of_tokens]
    set result {}
    if {[dict get $parsed leaf]} {
        if {[llength $of_tokens] == 0} {
            error "get_pins: -leaf needs -of with net: tokens"
        }
        check_of_prefixes get_pins $of_tokens {net}
        foreach of_token $of_tokens {
            foreach name_expr [default_to_unset [dict get $parsed name_exprs]] {
                set count [get_leaf_pins_cmd $of_token $name_expr $filter]
                if {$count < 0} {
                    error [last_error_cmd]
                }
                for {set i 0} {$i < $count} {incr i} {
                    lappend result [get_pins_at $i]
                }
            }
        }
        return [sort_tokens_cmd $result]
    }
    check_of_prefixes get_pins $of_tokens {instance}
    foreach of_token [default_to_unset $of_tokens] {
        foreach name_expr [default_to_unset [dict get $parsed name_exprs]] {
            set count [get_pins_cmd $of_token $name_expr $filter]
            if {$count < 0} {
                error [last_error_cmd]
            }
            for {set i 0} {$i < $count} {incr i} {
                lappend result [get_pins_at $i]
            }
        }
    }
    return [sort_tokens_cmd $result]
}
set get_pins_options [linsert $get_pins_options end-1 {-leaf {type flag required 0 description {With -of net: tokens: the pins of leaf instances (cells and placeholders, not hierarchical instances) on the electrical net each is part of across hierarchy, each from the current schematic}}}]
register_command_help get_pins \
    "get_pins \[<name-expr>...\] \[-of <token>...\] \[-leaf\] \[-filter <expr>\] \[-help\] - Returns the pins of instances, or the leaf pins on nets" \
    "Returns the pins matching the given names and filters - a pin being an instance's connection, e.g. the A in .A(net23). With -leaf, -of takes nets and the result is the pins of leaf instances on the whole electrical net each net is part of, through every level of hierarchy: get_pins -leaf -of net:u_mid2/n_mid gives every cell pin that net reaches, however many hierarchical ports it passes through. A leaf instance is one whose design has no schematic, or a schematic with no instances." \
    $get_pins_options {category Schematic}

# --- delete_net/update_net/update_instance: mutation side-effect
# overrides ---
#
# Overrides the three generated procs of the same name (sourced above
# from generated/tcl/le_tcl_procs_generated.tcl) - same "last proc definition
# wins" mechanism the get_instances/get_nets/get_ports overrides above
# use. delete_net always routes through delete_net_cascade_cmd - a Net
# delete needs the same Route-delete/PhysicalPort.net-clearing/Pin.net-
# clearing/Port.net-clearing side effects every time (section 5a).
# update_net/update_instance only need the rename-propagation path
# (rename_net_cmd/rename_instance_cmd) when their own -name flag is the
# *only* flag present - any other shape (a plain non-rename update, or a
# rename combined with some other field change in the same call) falls
# through to the original generated update_net_cmd/update_instance_cmd
# unchanged, since propagation only has meaning for a pure rename and
# there's no reason this override can't stay narrow. Help text/options
# tables below are copied verbatim from the generated procs (still the
# accurate flag-level documentation - only the dispatch body changes).

proc delete_net {args} {
    _return_usage_if_help delete_net $args
    if {[llength $args] != 1} {
        error "delete_net: exactly one argument (a Net id) is required"
    }
    if {[delete_net_cascade_cmd [lindex $args 0]] != 0} {
        error [last_error_cmd]
    }
    return 0
}
register_command_help delete_net "delete_net <id> \[-help\] - Logical connectivity net within a Schematic (Verilog wire/reg/logic) - one Net per bit for a multi-bit net, see .bus." "Deletes a net." {{<id> {type token required 1 description {Token of the net to delete}}} {-help {type flag required 0 description {Show this usage message and return immediately}}}}

proc update_net {id args} {
    _return_usage_if_help update_net [list $id {*}$args]
    if {[llength $args] == 0} {
        error "update_net: at least one -flag is required"
    }
    array set opts [_parse_options update_net {-schematic {} -bus {} -joined_to {} -non_default_rule {} -name {} -use {} -bit_index {} -shield_nets {} -constant {}} $args]

    if {$opts(-joined_to) ne {} && ![net_token_resolves $opts(-joined_to)]} {
        error "update_net: unknown net \"$opts(-joined_to)\" - expected a net:<name> token"
    }
    if {$opts(-non_default_rule) ne {} && ![non_default_rule_token_resolves $opts(-non_default_rule)]} {
        error "update_net: unknown non_default_rule \"$opts(-non_default_rule)\" - expected a non_default_rule:<name> token"
    }

    if {[llength $args] == 2 && $opts(-name) ne {}} {
        set new_id [rename_net_cmd $id $opts(-name)]
        if {$new_id eq {}} {
            error [last_error_cmd]
        }
        return $new_id
    }

    set new_id [update_net_cmd $id [expr {$opts(-schematic) ne {} ? 1 : 0}] $opts(-schematic) [expr {$opts(-bus) ne {} ? 1 : 0}] $opts(-bus) [_flag_given $args -joined_to] $opts(-joined_to) [_flag_given $args -non_default_rule] $opts(-non_default_rule) $opts(-name) [_clearable_flag $args -use $opts(-use)] $opts(-use) [_clearable_flag $args -bit_index $opts(-bit_index)] [expr {$opts(-bit_index) ne {} ? $opts(-bit_index) : 0}] [_flag_given $args -shield_nets] $opts(-shield_nets) \
        [_clearable_flag $args -constant $opts(-constant)] $opts(-constant)]
    if {$new_id eq {}} {
        error [last_error_cmd]
    }
    return $new_id
}
register_command_help update_net "update_net <id> \[-schematic <token>\] \[-bus <token>\] \[-joined_to <token>\] \[-non_default_rule <token>\] \[-name <str>\] \[-use <SignalUse>\] \[-bit_index <int>\] \[-shield_nets <str...>\] \[-constant <LogicValue>\] \[-help\] - Logical connectivity net within a Schematic (Verilog wire/reg/logic) - one Net per bit for a multi-bit net, see .bus" "Changes the given fields of a net; omitted flags leave a field unchanged." {{-schematic {type token required 0 description {Move it to this schematic (token)}}} {-bus {type token required 0 description {The NetBus this Net is one bit of, if it is part of a multi-bit net}}} {-joined_to {type token required 0 description {Another net of the same schematic that is the same signal as this one, e.g. a after Verilog's assign this = a; an empty value clears it}}} {-non_default_rule {type token required 0 description {The non-default rule this net is routed with, in place of the layers' default widths and spacings (DEF NETS NONDEFAULTRULE); an empty value clears it}}} {-name {type str required 0 description {The net's name - bracketed ("address[7]") for one bit of a bus, plain otherwise; unique within its schematic}}} {-use {type SignalUse required 0 description {What the net carries - SIGNAL when unset; an empty value clears it}}} {-bit_index {type int required 0 description {Which bit of -bus this net is; an empty value clears it}}} {-shield_nets {type str... required 0 description {The names of the nets this net is to be shielded with, usually a supply (DEF NETS SHIELDNET), e.g. VSS or {VDD VSS}; an empty value clears them}}} {-constant {type LogicValue required 0 description {The constant this net is tied to, e.g. by Verilog's assign this = 1'b0, supply0 or supply1; an empty value clears it}}} {-help {type flag required 0 description {Show this usage message and return immediately}}}}

proc update_instance {id args} {
    _return_usage_if_help update_instance [list $id {*}$args]
    if {[llength $args] == 0} {
        error "update_instance: at least one -flag is required"
    }
    array set opts [_parse_options update_instance {-schematic {} -reference_design {} -name {} -reference_name {} -location {} -rtl_text {} -source_file {} -diagnostic_summary {} -parameters {} -dont_touch {} -size_only {}} $args]

    if {[llength $args] == 2 && $opts(-name) ne {}} {
        set new_id [rename_instance_cmd $id $opts(-name)]
        if {$new_id eq {}} {
            error [last_error_cmd]
        }
        return $new_id
    }

    set location_vals $opts(-location)
    set has_location [expr {[llength $location_vals] > 0 ? 1 : 0}]
    if {$has_location && [llength $location_vals] != 2} {
        error "update_instance: -location expects 2 values {x y}, got [llength $location_vals]"
    }
    if {!$has_location} { set location_vals {0 0} }
    lassign $location_vals location_x_um location_y_um
    if {!$has_location && [_flag_given $args -location]} { set has_location 2 }
    set new_id [update_instance_cmd $id [expr {$opts(-schematic) ne {} ? 1 : 0}] $opts(-schematic) [expr {$opts(-reference_design) ne {} ? 1 : 0}] $opts(-reference_design) $opts(-name) \
        [_clearable_flag $args -reference_name $opts(-reference_name)] $opts(-reference_name) $has_location $location_x_um $location_y_um \
        [_clearable_flag $args -rtl_text $opts(-rtl_text)] $opts(-rtl_text) [_clearable_flag $args -source_file $opts(-source_file)] $opts(-source_file) \
        [_clearable_flag $args -diagnostic_summary $opts(-diagnostic_summary)] $opts(-diagnostic_summary) \
        [_flag_given $args -parameters] $opts(-parameters) \
        {*}[_bool_flag update_instance $args -dont_touch $opts(-dont_touch)] {*}[_bool_flag update_instance $args -size_only $opts(-size_only)]]
    if {$new_id eq {}} {
        error [last_error_cmd]
    }
    return $new_id
}
register_command_help update_instance "update_instance <id> \[-schematic <token>\] \[-reference_design <token>\] \[-name <str>\] \[-reference_name <str>\] \[-location <Point>\] \[-rtl_text <str>\] \[-source_file <str>\] \[-diagnostic_summary <str>\] \[-parameters <str...>\] \[-dont_touch <bool>\] \[-size_only <bool>\] \[-help\] - An instance of another design, or a placeholder for source code that could not be fully read" "Changes the given fields of an instance; omitted flags leave a field unchanged." {{-schematic {type token required 0 description {Move it to this schematic (token)}}} {-reference_design {type token required 0 description {The design it's an instance of, once resolved - never set for a placeholder instance}}} {-name {type str required 0 description {The instance's name - unique within its schematic}}} {-reference_name {type str required 0 description {The name of the referenced design, if known; an empty value clears it}}} {-location {type Point required 0 description {The location of the lower-left corner of this instance; an empty value clears it}}} {-rtl_text {type str required 0 description {The original source text, if this instance is a placeholder for source code that could not be fully read; an empty value clears it}}} {-source_file {type str required 0 description {The file rtl_text came from, if known; an empty value clears it}}} {-diagnostic_summary {type str required 0 description {A short explanation of why this instance's source could not be fully read, if available; an empty value clears it}}} {-parameters {type str... required 0 description {The parameter values this instance is given, each as NAME=value with the value written as in Verilog - of a module that was read, only those that differ from its defaults; an empty value clears them}}} {-dont_touch {type bool required 0 description {Whether optimization must leave this instance as it is: neither removed nor exchanged for another cell, with everything inside it unchanged too}}} {-size_only {type bool required 0 description {Whether optimization may only exchange this instance for another size of the same cell, and never remove it; an instance that is dont_touch too isn't exchanged either}}} {-help {type flag required 0 description {Show this usage message and return immediately}}}}

_trace_rollback_commands core
